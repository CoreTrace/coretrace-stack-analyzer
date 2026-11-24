// SPDX-License-Identifier: Apache-2.0
#include "analysis/ownership/OwnershipEngine.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace ctrace::stack::analysis::ownership
{
    namespace
    {

        /// Marks every resource `src` may hold with `add`; strong (replace) only when the
        /// contents name exactly one resource and the effect is guaranteed.
        void markHeld(AbstractState& s, const Contents& held, StateSet add, bool guaranteed)
        {
            for (const ResourceId r : held.resources)
            {
                // Transferring or releasing a conditional resource cannot make it exist
                // on the paths where its acquisition failed.
                if (s.resources[r].isOnly(OwnState::NotOwned))
                    continue;
                StateSet next = add;
                if (s.resources[r].has(OwnState::NotOwned))
                    next |= StateSet::of(OwnState::NotOwned);
                if (held.isExactly(r) && guaranteed)
                    s.resources[r] = next;
                else
                    s.resources[r] |= next;
            }
        }

        /// Hands what `held` names over to someone else (a global, the caller): a live resource
        /// becomes Escaped; a released one stays Released, since a new owner does not make freed
        /// memory live again. Strong only when the contents name exactly one resource.
        void handOver(AbstractState& s, const Contents& held)
        {
            for (const ResourceId r : held.resources)
            {
                StateSet next = s.resources[r];
                if (next.has(OwnState::Owned) || next.has(OwnState::Escaped))
                {
                    next.bits &= static_cast<std::uint8_t>(~StateSet::of(OwnState::Owned).bits);
                    next |= StateSet::of(OwnState::Escaped);
                }
                if (held.isExactly(r))
                    s.resources[r] = next;
                else
                    s.resources[r] |= next;
            }
        }

        void retargetLocations(AbstractState& s, ResourceId from, ResourceId to)
        {
            for (Contents& c : s.locations)
            {
                if (!c.holds(from))
                    continue;
                c.remove(from);
                c.add(to);
            }
        }

        void acquireInto(const OwnershipFacts& facts, AbstractState& s, std::uint32_t site,
                         LocationId dst, bool strong, Certainty certainty)
        {
            const ResourceId rn = newInstanceOf(site);
            const ResourceId ro = oldInstancesOf(site);
            // The previous instance, if any, becomes one of the "older" ones. "No older
            // instance" (NotOwned on `ro`) is now true exactly when there was no previous
            // instance, which `rn` says with its own NotOwned.
            StateSet older = s.resources[ro];
            older.bits &= static_cast<std::uint8_t>(~StateSet::of(OwnState::NotOwned).bits);
            s.resources[ro] = older | s.resources[rn];
            s.uncertain[ro] = s.uncertain[ro] || s.uncertain[rn];
            retargetLocations(s, rn, ro);
            // Written straight into the caller's object or a global: handed over, not owned
            // here. Into a local slot: an obligation of this function.
            const LocationKind kind = facts.locations[dst].kind;
            const bool handedOver =
                kind == LocationKind::NonLocal || kind == LocationKind::ArgPointee;
            s.resources[rn] = StateSet::of(handedOver ? OwnState::Escaped : OwnState::Owned);
            // A contract whose condition was not tested: acquired or not, both possible.
            if (certainty == Certainty::Conditional)
                s.resources[rn] |= StateSet::of(OwnState::NotOwned);
            s.uncertain[rn] = certainty == Certainty::Unknown;

            Contents& c = s.locations[dst];
            if (strong)
                c = Contents{};
            c.add(rn);
        }

    } // namespace

    StateSet applyTransformer(const ParamTransformer& t, StateSet in)
    {
        StateSet out = StateSet::none();
        for (std::size_t i = 0; i < t.images.size(); ++i)
        {
            if (in.bits & (1u << i))
                out |= t[i];
        }
        return out;
    }

    ParamTransformer composeTransformers(const ParamTransformer& first,
                                         const ParamTransformer& then)
    {
        ParamTransformer out;
        out.uncertainInputs = first.uncertainInputs;
        for (std::size_t i = 0; i < out.images.size(); ++i)
        {
            out[i] = applyTransformer(then, first[i]);
            if (then.isUncertain(first[i]))
                out.uncertainInputs |= StateSet::of(static_cast<OwnState>(i));
        }
        return out;
    }

    void joinTransformer(ParamTransformer& into, const ParamTransformer& other)
    {
        for (std::size_t i = 0; i < into.images.size(); ++i)
            into[i] |= other[i];
        into.uncertainInputs |= other.uncertainInputs;
    }

    namespace
    {
        /// An Exit may declare that some resources cannot be judged there (an exceptional
        /// exit taken before the very call that would release them). The marking applies to
        /// the recorded state only, never to the path that continues.
        void markExitUncertainty(const Event& exitEvent, AbstractState& recorded)
        {
            for (const LocationId loc : exitEvent.args)
            {
                if (loc >= recorded.locations.size())
                    continue;
                for (const ResourceId r : recorded.locations[loc].resources)
                    recorded.uncertain[r] = true;
            }
        }
    } // namespace

    void applyEvent(const OwnershipFacts& facts, const Event& e, AbstractState& s)
    {
        if (!s.reached)
            return;

        switch (e.kind)
        {
        case Event::Kind::Acquire:
            acquireInto(facts, s, e.site, e.dst, e.strong, e.certainty);
            break;

        case Event::Kind::Release:
        {
            const Contents held = s.locations[e.src];
            markHeld(s, held, StateSet::of(OwnState::Released),
                     e.certainty == Certainty::Guaranteed);
            break;
        }

        case Event::Kind::Copy:
        {
            const Contents src = s.locations[e.src];
            Contents& dst = s.locations[e.dst];
            if (e.strong && facts.locations[e.dst].strongUpdatable)
                dst = src;
            else
                dst.merge(src);
            const LocationKind kind = facts.locations[e.dst].kind;
            if (kind == LocationKind::NonLocal || kind == LocationKind::ArgPointee)
                handOver(s, src);
            break;
        }

        case Event::Kind::Overwrite:
        {
            Contents& dst = s.locations[e.dst];
            Contents value;
            if (e.unknownValue)
                value.mayUnknown = true;
            else
                value.mayNull = true;
            if (e.strong && facts.locations[e.dst].strongUpdatable)
                dst = value;
            else
                dst.merge(value);
            break;
        }

        case Event::Kind::Return:
        {
            const Contents held = s.locations[e.src];
            handOver(s, held);
            break;
        }

        case Event::Kind::AddressEscape:
        {
            Contents& c = s.locations[e.dst];
            for (const ResourceId r : c.resources)
            {
                s.resources[r] |= StateSet::of(OwnState::Escaped);
                s.uncertain[r] = true;
            }
            c.mayUnknown = true;
            break;
        }

        case Event::Kind::UnknownCall:
        {
            for (const LocationId loc : e.args)
            {
                for (const ResourceId r : s.locations[loc].resources)
                {
                    // Unknown code may release or keep a live resource; it cannot make a
                    // released one live again, nor one that was never acquired exist.
                    if (!s.resources[r].has(OwnState::Owned) &&
                        !s.resources[r].has(OwnState::Escaped))
                        continue;
                    s.resources[r] |=
                        StateSet::of(OwnState::Released) | StateSet::of(OwnState::Escaped);
                    s.uncertain[r] = true;
                }
            }
            break;
        }

        case Event::Kind::Call:
        {
            for (const auto& [loc, transformer] : e.call.params)
            {
                const Contents held = s.locations[loc];
                for (const ResourceId r : held.resources)
                {
                    s.uncertain[r] = s.uncertain[r] || transformer.isUncertain(s.resources[r]);
                    const StateSet image = applyTransformer(transformer, s.resources[r]);
                    if (held.isExactly(r))
                        s.resources[r] = image;
                    else
                        s.resources[r] |= image;
                }
            }
            // The callee rewrote the caller's slot on every exit: a strong update, as for an
            // out-param it certainly wrote. Only the slot changes: the resources it held keep the
            // state the transformers gave them, for every other copy that still names them.
            for (const auto& [loc, overwrite] : e.call.overwrites)
            {
                Contents value;
                value.mayNull = overwrite.mayNull;
                value.mayUnknown = overwrite.mayUnknown;
                if (e.call.overwritesCertain)
                    s.locations[loc] = value;
                else
                    s.locations[loc].merge(value);
            }
            if (e.call.retDest)
            {
                acquireInto(facts, s, e.call.site, *e.call.retDest, /*strong=*/true,
                            e.call.retCertainty);
            }
            for (std::size_t i = 0; i < e.call.outArgs.size(); ++i)
            {
                const auto& [loc, certainty] = e.call.outArgs[i];
                const std::uint32_t site =
                    i < e.call.outArgSites.size() ? e.call.outArgSites[i] : e.call.site;
                // The callee certainly wrote the slot: a strong update, whatever else may
                // touch the slot elsewhere.
                acquireInto(facts, s, site, loc, /*strong=*/certainty == Certainty::Guaranteed,
                            certainty);
            }
            break;
        }

        case Event::Kind::ContractResolved:
        {
            const ResourceId rn = newInstanceOf(e.site);
            if (!e.unknownValue)
            {
                // Acquired: the "not acquired" alternative is gone.
                s.resources[rn].bits &=
                    static_cast<std::uint8_t>(~StateSet::of(OwnState::NotOwned).bits);
                if (s.resources[rn].empty())
                    s.resources[rn] = StateSet::of(OwnState::Owned);
                break;
            }
            s.resources[rn] = StateSet::of(OwnState::NotOwned);
            for (Contents& c : s.locations)
            {
                if (!c.holds(rn))
                    continue;
                c.remove(rn);
                c.mayNull = true;
            }
            break;
        }

        case Event::Kind::Exit:
        case Event::Kind::Use:
            break;
        }
    }

    namespace
    {
        /// Calls visit(useEvent, stateBefore) for each Use of every reached block and of its
        /// outgoing edges, replayed from the stabilised in-states.
        template <typename Visit>
        void forEachUse(const OwnershipFacts& facts, const OwnershipResult& result, Visit visit)
        {
            const auto step = [&](const Event& e, AbstractState& s)
            {
                if (e.kind == Event::Kind::Use)
                    visit(e, static_cast<const AbstractState&>(s));
                applyEvent(facts, e, s);
            };
            for (std::uint32_t block = 0; block < facts.blocks.size(); ++block)
            {
                if (block >= result.in.size() || !result.in[block].reached)
                    continue;
                AbstractState state = result.in[block];
                for (const Event& e : facts.blocks[block].events)
                    step(e, state);
                for (const Edge& edge : facts.edges)
                {
                    if (edge.from != block)
                        continue;
                    AbstractState along = state;
                    for (const Event& e : edge.events)
                        step(e, along);
                }
            }
        }
    } // namespace

    std::vector<ReleasedUse> releasedUses(const OwnershipFacts& facts,
                                          const OwnershipResult& result)
    {
        std::vector<ReleasedUse> found;
        if (result.incomplete)
            return found;
        forEachUse(facts, result,
                   [&](const Event& e, const AbstractState& s)
                   {
                       for (const ResourceId r : s.locations[e.src].resources)
                       {
                           // Released on every path where it exists: a certain release through
                           // an exact handle came last, whatever was uncertain before it.
                           StateSet existing = s.resources[r];
                           existing.bits &=
                               static_cast<std::uint8_t>(~StateSet::of(OwnState::NotOwned).bits);
                           if (s.resources[r].has(OwnState::Released) &&
                               (!s.uncertain[r] || existing.isOnly(OwnState::Released)))
                               found.push_back({&e, r});
                       }
                   });
        return found;
    }

    namespace
    {
        constexpr StateSet kOwnedInput = StateSet::of(OwnState::Owned);

        /// A parameter that releases an owned resource on some normal exit, knowingly.
        bool releasesOwned(const ParamTransformer& t)
        {
            return t[static_cast<std::size_t>(OwnState::Owned)].has(OwnState::Released) &&
                   !t.isUncertain(kOwnedInput);
        }

        /// A parameter that releases an owned resource on every normal exit, knowingly.
        bool alwaysReleasesOwned(const ParamTransformer& t)
        {
            return t[static_cast<std::size_t>(OwnState::Owned)].isOnly(OwnState::Released) &&
                   !t.isUncertain(kOwnedInput);
        }

        /// A parameter through which an owned resource may be released, even by unknown code.
        bool mayReleaseOwned(const ParamTransformer& t)
        {
            return t[static_cast<std::size_t>(OwnState::Owned)].has(OwnState::Released) ||
                   t.isUncertain(kOwnedInput);
        }

        /// The states of `r` on the paths where it exists.
        StateSet existingStates(const AbstractState& s, ResourceId r)
        {
            StateSet st = s.resources[r];
            st.bits &= static_cast<std::uint8_t>(~StateSet::of(OwnState::NotOwned).bits);
            return st;
        }

        ReleaseOutcome judgeContents(const AbstractState& s, const Contents& held)
        {
            if (held.resources.empty())
                return held.mayNull && !held.mayUnknown ? ReleaseOutcome::Checked
                                                        : ReleaseOutcome::Unknown;
            const auto releasedEverywhere = [&](ResourceId r)
            { return existingStates(s, r).isOnly(OwnState::Released); };
            const auto owned = [&](ResourceId r)
            { return existingStates(s, r).isOnly(OwnState::Owned) && !s.uncertain[r]; };
            if (held.resources.size() == 1 && !held.mayNull && !held.mayUnknown)
            {
                // One possible target: "may be Released" means some path releases it twice (or
                // a correlation the engine does not follow, #105). Same filter as releasedUses.
                const ResourceId r = held.resources.front();
                if (s.resources[r].has(OwnState::Released) &&
                    (!s.uncertain[r] || releasedEverywhere(r)))
                    return ReleaseOutcome::Detected;
                return owned(r) ? ReleaseOutcome::Checked : ReleaseOutcome::Unknown;
            }
            // Several possibilities: the join may pair "released" with "the location holds
            // something else", so every resource must be released wherever it exists.
            if (std::all_of(held.resources.begin(), held.resources.end(), releasedEverywhere))
                return ReleaseOutcome::Detected;
            if (!held.mayUnknown &&
                std::all_of(held.resources.begin(), held.resources.end(), owned))
                return ReleaseOutcome::Checked;
            return ReleaseOutcome::Unknown;
        }

        bool shareResource(const Contents& a, const Contents& b)
        {
            return std::any_of(a.resources.begin(), a.resources.end(),
                               [&](ResourceId r) { return b.holds(r); });
        }
    } // namespace

    OwnershipFacts withUnknownAtEntry(const OwnershipFacts& facts, const std::vector<bool>& isSlot)
    {
        OwnershipFacts prepared = facts;
        std::vector<bool> written(facts.locations.size(), false);
        const auto markWritten = [&written](const Event& e)
        {
            switch (e.kind)
            {
            case Event::Kind::Acquire:
            case Event::Kind::Copy:
            case Event::Kind::Overwrite:
                written[e.dst] = true;
                break;
            case Event::Kind::Call:
                if (e.call.retDest)
                    written[*e.call.retDest] = true;
                for (const auto& [loc, certainty] : e.call.outArgs)
                    written[loc] = true;
                break;
            default:
                break;
            }
        };
        for (const Block& block : facts.blocks)
            std::for_each(block.events.begin(), block.events.end(), markWritten);
        for (const Edge& edge : facts.edges)
            std::for_each(edge.events.begin(), edge.events.end(), markWritten);

        std::vector<Event> unknownAtEntry;
        for (LocationId loc = 0; loc < facts.locations.size(); ++loc)
        {
            const LocationKind kind = facts.locations[loc].kind;
            const bool slot = loc < isSlot.size() && isSlot[loc];
            // An SSA value is written once, before any use, by the event that defines it.
            const bool definedValue = kind == LocationKind::Local && !slot && written[loc];
            if (kind == LocationKind::Return || definedValue)
                continue;
            Event e;
            e.kind = Event::Kind::Overwrite;
            e.dst = loc;
            e.unknownValue = true;
            unknownAtEntry.push_back(e);
        }
        if (!prepared.blocks.empty())
            prepared.blocks[0].events.insert(prepared.blocks[0].events.begin(),
                                             unknownAtEntry.begin(), unknownAtEntry.end());
        return prepared;
    }

    std::vector<ReleaseVerdict> judgeReleases(const OwnershipFacts& facts,
                                              const OwnershipResult& result)
    {
        std::vector<ReleaseVerdict> verdicts;
        if (result.incomplete)
            return verdicts;

        // One verdict per (instruction, location): copies of a release must agree.
        std::map<std::pair<std::uint32_t, LocationId>, std::size_t> indexOf;
        const auto record = [&](std::uint32_t instruction, LocationId loc, ReleaseOutcome outcome,
                                const Contents& held)
        {
            const auto [it, inserted] = indexOf.try_emplace({instruction, loc}, verdicts.size());
            if (inserted)
            {
                ReleaseVerdict v;
                v.instructionIndex = instruction;
                v.location = loc;
                // Detected: every resource held is released, the first one names them.
                v.resource = held.resources.empty() ? 0 : held.resources.front();
                v.outcome = outcome;
                verdicts.push_back(v);
            }
            else if (verdicts[it->second].outcome != outcome)
            {
                verdicts[it->second].outcome = ReleaseOutcome::Unknown;
            }
        };

        // Every parameter of a call is judged on the state before the call: a per-parameter
        // summary does not tell whether two possible releases happen on the same path.
        const auto judgeCall = [&](const Event& e, const AbstractState& s)
        {
            const auto& params = e.call.params;
            std::vector<std::optional<ReleaseOutcome>> outcome(params.size());
            for (std::size_t k = 0; k < params.size(); ++k)
            {
                if (releasesOwned(params[k].second))
                    outcome[k] = judgeContents(s, s.locations[params[k].first]);
            }
            for (std::size_t k = 0; k < params.size(); ++k)
            {
                if (!outcome[k])
                    continue;
                const Contents& mine = s.locations[params[k].first];
                for (std::size_t j = 0; j < params.size(); ++j)
                {
                    const Contents& theirs = s.locations[params[j].first];
                    if (j == k || !shareResource(mine, theirs))
                        continue;
                    // Overlapping targets are not the same target on the same path
                    // (`if (c) { x = a; y = b; } else { x = b; y = a; }`): only one exact
                    // resource, held by both, is.
                    const bool sameTarget = mine.resources.size() == 1 &&
                                            mine.isExactly(mine.resources.front()) &&
                                            theirs.isExactly(mine.resources.front());
                    if (sameTarget && outcome[j] && alwaysReleasesOwned(params[k].second) &&
                        alwaysReleasesOwned(params[j].second))
                    {
                        // Both always run on the same resource: the call releases it twice.
                        // The later parameter carries it (the order inside the callee is
                        // unknown).
                        if (k > j)
                            outcome[k] = ReleaseOutcome::Detected;
                    }
                    else if (mayReleaseOwned(params[j].second) &&
                             *outcome[k] == ReleaseOutcome::Checked)
                    {
                        // A second release of the same resource by this call is neither
                        // established nor excluded: no verdict either way.
                        outcome[k] = ReleaseOutcome::Unknown;
                    }
                }
            }
            for (std::size_t k = 0; k < params.size(); ++k)
            {
                if (outcome[k])
                    record(e.instructionIndex, params[k].first, *outcome[k],
                           s.locations[params[k].first]);
            }
        };

        const auto step = [&](const Event& e, AbstractState& s)
        {
            if (e.kind == Event::Kind::Release)
                record(e.instructionIndex, e.src, judgeContents(s, s.locations[e.src]),
                       s.locations[e.src]);
            else if (e.kind == Event::Kind::Call)
                judgeCall(e, s);
            applyEvent(facts, e, s);
        };
        for (std::uint32_t block = 0; block < facts.blocks.size(); ++block)
        {
            if (block >= result.in.size() || !result.in[block].reached)
                continue;
            AbstractState state = result.in[block];
            for (const Event& e : facts.blocks[block].events)
                step(e, state);
            for (const Edge& edge : facts.edges)
            {
                if (edge.from != block)
                    continue;
                AbstractState along = state;
                for (const Event& e : edge.events)
                    step(e, along);
            }
        }
        return verdicts;
    }

    OwnershipResult solve(const OwnershipFacts& facts, const AbstractState& entry,
                          unsigned iterationLimit)
    {
        OwnershipResult result;
        const std::size_t blockCount = facts.blocks.size();
        const AbstractState bottom =
            AbstractState::bottom(entry.resources.size(), entry.locations.size());
        result.in.assign(blockCount, bottom);
        result.out.assign(blockCount, bottom);
        if (blockCount == 0)
            return result;

        std::vector<std::vector<const Edge*>> successors(blockCount);
        for (const Edge& e : facts.edges)
        {
            if (e.from < blockCount && e.to < blockCount)
                successors[e.from].push_back(&e);
        }

        result.in[0] = entry;
        const unsigned maxIterations = iterationLimit != 0
                                           ? iterationLimit
                                           : std::max(64u, static_cast<unsigned>(blockCount) * 16u);

        std::deque<std::uint32_t> worklist{0};
        std::vector<bool> queued(blockCount, false);
        queued[0] = true;
        unsigned iterations = 0;

        while (!worklist.empty())
        {
            if (++iterations > maxIterations)
            {
                result.incomplete = true;
                return result;
            }
            const std::uint32_t block = worklist.front();
            worklist.pop_front();
            queued[block] = false;
            ++result.blockVisits;

            AbstractState state = result.in[block];
            for (const Event& e : facts.blocks[block].events)
                applyEvent(facts, e, state);
            result.out[block] = state;

            for (const Edge* edge : successors[block])
            {
                AbstractState along = state;
                for (const Event& e : edge->events)
                    applyEvent(facts, e, along);
                AbstractState merged = result.in[edge->to];
                merged.join(along);
                if (!(merged == result.in[edge->to]))
                {
                    result.in[edge->to] = std::move(merged);
                    if (!queued[edge->to])
                    {
                        queued[edge->to] = true;
                        worklist.push_back(edge->to);
                    }
                }
            }
        }

        // Exits are read off the stabilised states, in block/event order; an Exit on an
        // edge sees the source block's out state after the edge's own events.
        for (std::uint32_t block = 0; block < blockCount; ++block)
        {
            if (!result.in[block].reached)
                continue;
            AbstractState state = result.in[block];
            for (std::uint32_t i = 0; i < facts.blocks[block].events.size(); ++i)
            {
                const Event& e = facts.blocks[block].events[i];
                if (e.kind == Event::Kind::Exit)
                {
                    ExitRecord record;
                    record.state = state;
                    markExitUncertainty(e, record.state);
                    record.block = block;
                    record.eventIndex = i;
                    record.exceptional = e.exceptional;
                    result.exits.push_back(std::move(record));
                }
                applyEvent(facts, e, state);
            }
            for (std::uint32_t edgeIndex = 0; edgeIndex < facts.edges.size(); ++edgeIndex)
            {
                const Edge& edge = facts.edges[edgeIndex];
                if (edge.from != block)
                    continue;
                AbstractState along = state;
                for (std::uint32_t i = 0; i < edge.events.size(); ++i)
                {
                    const Event& e = edge.events[i];
                    if (e.kind == Event::Kind::Exit)
                    {
                        ExitRecord record;
                        record.state = along;
                        markExitUncertainty(e, record.state);
                        record.block = block;
                        record.eventIndex = i;
                        record.edge = edgeIndex;
                        record.exceptional = e.exceptional;
                        result.exits.push_back(std::move(record));
                    }
                    applyEvent(facts, e, along);
                }
            }
        }
        return result;
    }

    void
    replay(const OwnershipFacts& facts, const OwnershipResult& result, std::uint32_t block,
           const std::function<void(std::uint32_t, const AbstractState&, const AbstractState&)>& cb)
    {
        if (block >= result.in.size() || !result.in[block].reached)
            return;
        AbstractState state = result.in[block];
        for (std::uint32_t i = 0; i < facts.blocks[block].events.size(); ++i)
        {
            const AbstractState before = state;
            applyEvent(facts, facts.blocks[block].events[i], state);
            cb(i, before, state);
        }
    }

    namespace
    {
        constexpr std::array<OwnState, 4> kAllStates = {OwnState::NotOwned, OwnState::Owned,
                                                        OwnState::Released, OwnState::Escaped};

        /// Whether the fresh resources of the function end up exactly/possibly in a location
        /// of the given kind on the exits of the given kind.
        Certainty freshResourceCertainty(const OwnershipFacts& facts, const OwnershipResult& res,
                                         bool exceptional, LocationKind kind, const ArgPath& path,
                                         ResourceId paramResourceLowerBound)
        {
            bool sawExit = false;
            bool always = true;
            bool sometimes = false;
            for (const ExitRecord& exit : res.exits)
            {
                if (exit.exceptional != exceptional)
                    continue;
                sawExit = true;
                bool exact = false;
                bool possible = false;
                for (LocationId loc = 0; loc < facts.locations.size(); ++loc)
                {
                    const Location& location = facts.locations[loc];
                    if (location.kind != kind ||
                        (kind == LocationKind::ArgPointee && !(location.path == path)))
                        continue;
                    const Contents& c = exit.state.locations[loc];
                    for (const ResourceId r : c.resources)
                    {
                        if (r >= paramResourceLowerBound)
                            continue; // a parameter's resource, not a fresh one
                        if (exit.state.uncertain[r])
                            return Certainty::Unknown;
                        if (exit.state.resources[r].isOnly(OwnState::NotOwned))
                            continue;
                        possible = true;
                        // Returned/stored through an out-arg it is Escaped; acquired straight
                        // into the out-arg it is still Owned. Both are fresh handovers.
                        if (c.isExactly(r) && !exit.state.resources[r].has(OwnState::NotOwned))
                            exact = true;
                    }
                }
                always = always && exact;
                sometimes = sometimes || possible;
            }
            if (!sawExit || !sometimes)
                return Certainty::Unknown;
            return always ? Certainty::Guaranteed : Certainty::Conditional;
        }
    } // namespace

    namespace
    {
        /// The kind of the fresh resource found in the given locations on the given exits.
        std::string freshResourceKind(const OwnershipFacts& facts, const OwnershipResult& res,
                                      bool exceptional, LocationKind kind, const ArgPath& path,
                                      ResourceId paramResourceLowerBound)
        {
            for (const ExitRecord& exit : res.exits)
            {
                if (exit.exceptional != exceptional)
                    continue;
                for (LocationId loc = 0; loc < facts.locations.size(); ++loc)
                {
                    const Location& location = facts.locations[loc];
                    if (location.kind != kind ||
                        (kind == LocationKind::ArgPointee && !(location.path == path)))
                        continue;
                    for (const ResourceId r : exit.state.locations[loc].resources)
                    {
                        if (r >= paramResourceLowerBound)
                            continue;
                        const std::uint32_t site = r / 2u;
                        if (site < facts.siteKinds.size())
                            return facts.siteKinds[site];
                    }
                }
            }
            return {};
        }

        /// Whether an event may replace what one of `targets` holds, once those locations are
        /// strongly updatable: a weak write only adds to them.
        bool replacesSome(const OwnershipFacts& facts, const std::vector<bool>& targets)
        {
            const auto target = [&](LocationId loc)
            { return loc < targets.size() && targets[loc]; };
            const auto replaces = [&](const Event& e)
            {
                switch (e.kind)
                {
                case Event::Kind::Acquire:
                case Event::Kind::Copy:
                case Event::Kind::Overwrite:
                    return e.strong && target(e.dst);
                case Event::Kind::Call:
                    return (e.call.retDest && target(*e.call.retDest)) ||
                           std::any_of(e.call.outArgs.begin(), e.call.outArgs.end(),
                                       [&](const auto& out)
                                       {
                                           return out.second == Certainty::Guaranteed &&
                                                  target(out.first);
                                       }) ||
                           (e.call.overwritesCertain &&
                            std::any_of(e.call.overwrites.begin(), e.call.overwrites.end(),
                                        [&](const auto& overwrite)
                                        { return target(overwrite.first); }));
                default:
                    return false;
                }
            };
            for (const Block& block : facts.blocks)
                if (std::any_of(block.events.begin(), block.events.end(), replaces))
                    return true;
            for (const Edge& edge : facts.edges)
                if (std::any_of(edge.events.begin(), edge.events.end(), replaces))
                    return true;
            return false;
        }
    } // namespace

    FunctionOwnershipSummary computeSummary(const OwnershipFacts& facts, unsigned iterationLimit,
                                            SummaryWork* work)
    {
        FunctionOwnershipSummary summary;
        const auto solveCounted = [&](const OwnershipFacts& solved, const AbstractState& entry)
        {
            OwnershipResult res = solve(solved, entry, iterationLimit);
            if (work)
            {
                ++work->solves;
                work->blockVisits += res.blockVisits;
            }
            return res;
        };

        // Parameters (by value, then pointees) get their own resources, numbered after the
        // function's sites.
        const std::uint32_t paramSiteBase = facts.siteCount;
        const std::size_t paramTotal = facts.paramLocations.size() + facts.pointeeLocations.size();
        const std::size_t resourceCount = 2u * (paramSiteBase + paramTotal);
        const auto paramLocationAt = [&](std::size_t p) -> LocationId
        {
            return p < facts.paramLocations.size()
                       ? facts.paramLocations[p].second
                       : facts.pointeeLocations[p - facts.paramLocations.size()].second;
        };

        // Every parameter gets a resource of its own, in the given entry state.
        const auto entryWith = [&](OwnState state)
        {
            AbstractState entry = AbstractState::entry(resourceCount, facts.locations.size());
            for (std::size_t p = 0; p < paramTotal; ++p)
            {
                const ResourceId r = newInstanceOf(paramSiteBase + static_cast<std::uint32_t>(p));
                entry.locations[paramLocationAt(p)].add(r);
                entry.resources[r] = StateSet::of(state);
            }
            return entry;
        };

        // One solve per entry state, every parameter in that state. An event acts on a resource
        // from that resource's own state, and what a location holds never depends on any state;
        // paths join resource by resource. So each parameter ends as it would in a solve where
        // only it starts in that state and the others start Owned. The solve with every
        // parameter Owned also gives the fresh resources; without parameters it is the only one.
        bool anyNormal = false;
        bool anyExceptional = false;
        std::vector<ParamTransformer> normal(paramTotal);
        std::vector<ParamTransformer> exceptional(paramTotal);
        OwnershipResult res;
        for (const OwnState state : kAllStates)
        {
            if (paramTotal == 0 && state != OwnState::Owned)
                continue;
            OwnershipResult solved = solveCounted(facts, entryWith(state));
            if (solved.incomplete)
            {
                summary.incomplete = true;
                return summary;
            }
            for (const ExitRecord& exit : solved.exits)
            {
                (exit.exceptional ? anyExceptional : anyNormal) = true;
                for (std::size_t p = 0; p < paramTotal; ++p)
                {
                    const ResourceId r =
                        newInstanceOf(paramSiteBase + static_cast<std::uint32_t>(p));
                    ParamTransformer& t = exit.exceptional ? exceptional[p] : normal[p];
                    t[static_cast<std::size_t>(state)] |= exit.state.resources[r];
                    if (exit.state.uncertain[r])
                        t.uncertainInputs |= StateSet::of(state);
                }
            }
            if (state == OwnState::Owned)
                res = std::move(solved);
        }
        for (std::size_t p = 0; p < paramTotal; ++p)
        {
            if (p < facts.paramLocations.size())
            {
                const unsigned argIndex = facts.paramLocations[p].first;
                summary.normal.params[argIndex] = normal[p];
                summary.exceptional.params[argIndex] = exceptional[p];
            }
            else
            {
                const ArgPath& path = facts.pointeeLocations[p - facts.paramLocations.size()].first;
                summary.normal.pointeeParams[path] = normal[p];
                summary.exceptional.pointeeParams[path] = exceptional[p];
            }
        }

        // Fresh resources and used arguments: read off the solve with every parameter Owned.
        const ResourceId paramResourceLowerBound = newInstanceOf(paramSiteBase);
        forEachUse(facts, res,
                   [&](const Event& e, const AbstractState& s)
                   {
                       for (const ResourceId r : s.locations[e.src].resources)
                       {
                           if (r < paramResourceLowerBound)
                               continue; // one of the function's own resources
                           const std::size_t p = r / 2u - paramSiteBase;
                           if (p < facts.paramLocations.size())
                               summary.usedArgs.push_back(facts.paramLocations[p].first);
                       }
                   });
        std::sort(summary.usedArgs.begin(), summary.usedArgs.end());
        summary.usedArgs.erase(std::unique(summary.usedArgs.begin(), summary.usedArgs.end()),
                               summary.usedArgs.end());
        summary.normal.returns.certainty = freshResourceCertainty(
            facts, res, false, LocationKind::Return, ArgPath{}, paramResourceLowerBound);
        summary.normal.returns.kind = freshResourceKind(facts, res, false, LocationKind::Return,
                                                        ArgPath{}, paramResourceLowerBound);
        summary.exceptional.returns.certainty = Certainty::Unknown;
        for (LocationId loc = 0; loc < facts.locations.size(); ++loc)
        {
            const Location& location = facts.locations[loc];
            if (location.kind != LocationKind::ArgPointee)
                continue;
            for (const bool exceptional : {false, true})
            {
                const Certainty c =
                    freshResourceCertainty(facts, res, exceptional, LocationKind::ArgPointee,
                                           location.path, paramResourceLowerBound);
                if (c == Certainty::Unknown)
                    continue;
                FreshResource fresh;
                fresh.certainty = c;
                fresh.kind = freshResourceKind(facts, res, exceptional, LocationKind::ArgPointee,
                                               location.path, paramResourceLowerBound);
                (exceptional ? summary.exceptional : summary.normal).outArgs[location.path] =
                    std::move(fresh);
            }
        }
        // Pointees the function rewrites on every exit of a kind, read off one more solve with
        // every parameter Owned, where its writes to a pointee are strong updates: a pointee is
        // one cell of the caller's memory, named by an argument and a constant offset. (A pointee
        // reached through a pointer slot may change cells; the other solves keep weak updates.)
        // Only a strong write can take out of a pointee what the caller passed: without one, no
        // solve.
        std::vector<bool> isPointee(facts.locations.size(), false);
        for (const auto& [path, loc] : facts.pointeeLocations)
            if (!path.viaPointerSlot)
                isPointee[loc] = true;
        const bool replacesPointee = replacesSome(facts, isPointee);
        OwnershipResult rewritten;
        if (replacesPointee)
        {
            OwnershipFacts strongPointees = facts;
            for (LocationId loc = 0; loc < isPointee.size(); ++loc)
                if (isPointee[loc])
                    strongPointees.locations[loc].strongUpdatable = true;
            rewritten = solveCounted(strongPointees, entryWith(OwnState::Owned));
        }
        if (replacesPointee && !rewritten.incomplete)
        {
            for (std::size_t p = facts.paramLocations.size(); p < paramTotal; ++p)
            {
                const auto& [path, loc] = facts.pointeeLocations[p - facts.paramLocations.size()];
                if (path.viaPointerSlot)
                    continue;
                const ResourceId passed =
                    newInstanceOf(paramSiteBase + static_cast<std::uint32_t>(p));
                for (const bool exceptional : {false, true})
                {
                    bool sawExit = false;
                    bool rewrittenOnEach = true;
                    PointeeOverwrite value;
                    for (const ExitRecord& exit : rewritten.exits)
                    {
                        if (exit.exceptional != exceptional)
                            continue;
                        sawExit = true;
                        const Contents& c = exit.state.locations[loc];
                        rewrittenOnEach = rewrittenOnEach && !c.holds(passed);
                        value.mayNull = value.mayNull || c.mayNull;
                        // A resource (fresh, or another parameter's) or a value nobody tracks
                        // cannot be named in the caller: unknown there. A fresh one comes back
                        // through `outArgs`.
                        value.mayUnknown =
                            value.mayUnknown || c.mayUnknown || !c.resources.empty() || c.empty();
                    }
                    if (sawExit && rewrittenOnEach)
                        (exceptional ? summary.exceptional : summary.normal)
                            .overwrittenPointees[path] = value;
                }
            }
        }
        summary.normal.present = anyNormal;
        summary.exceptional.present = anyExceptional;
        return summary;
    }

    bool sameSummary(const FunctionOwnershipSummary& a, const FunctionOwnershipSummary& b)
    {
        const auto sameExit = [](const ExitTransformer& x, const ExitTransformer& y)
        {
            return x.present == y.present && x.returns == y.returns && x.outArgs == y.outArgs &&
                   x.params == y.params && x.pointeeParams == y.pointeeParams &&
                   x.overwrittenPointees == y.overwrittenPointees;
        };
        return a.incomplete == b.incomplete && a.usedArgs == b.usedArgs &&
               sameExit(a.normal, b.normal) && sameExit(a.exceptional, b.exceptional);
    }

    std::vector<FunctionOwnershipSummary> computeSummaryFixpoint(
        std::size_t count,
        const std::function<FunctionOwnershipSummary(std::size_t, const ConsultSummary&)>& compute,
        unsigned maxRounds, SummaryFixpointWork* work)
    {
        std::vector<FunctionOwnershipSummary> summaries(count);
        // A summary's version grows each time it changes. A computation records the version of
        // every summary it consults; while none of them has changed since, computing again would
        // give the same summary, so it is kept.
        std::vector<std::uint64_t> version(count, 0);
        std::vector<std::optional<std::vector<std::pair<std::size_t, std::uint64_t>>>> consulted(
            count);
        for (unsigned round = 0; round < maxRounds; ++round)
        {
            if (work)
                ++work->rounds;
            bool changed = false;
            for (std::size_t i = 0; i < count; ++i)
            {
                if (consulted[i] &&
                    std::all_of(consulted[i]->begin(), consulted[i]->end(), [&](const auto& input)
                                { return version[input.first] == input.second; }))
                {
                    if (work)
                        ++work->reused;
                    continue;
                }
                std::vector<std::pair<std::size_t, std::uint64_t>> inputs;
                const ConsultSummary consult = [&](std::size_t j) -> const FunctionOwnershipSummary&
                {
                    inputs.emplace_back(j, version[j]);
                    return summaries[j];
                };
                FunctionOwnershipSummary next = compute(i, consult);
                if (work)
                    ++work->computations;
                consulted[i] = std::move(inputs);
                if (!sameSummary(summaries[i], next))
                {
                    summaries[i] = std::move(next);
                    ++version[i];
                    changed = true;
                }
            }
            if (!changed)
                return summaries;
        }
        // No fixpoint within budget: nothing computed here may be trusted.
        for (FunctionOwnershipSummary& summary : summaries)
            summary.incomplete = true;
        return summaries;
    }
} // namespace ctrace::stack::analysis::ownership
