; SPDX-License-Identifier: Apache-2.0
; The def file of a pair on 32-bit PowerPC Linux, in optimized IR without debug information: a
; function copies a va_list into the one of its caller through a pointer that a structure holds.
; Read by check_uninitialized_va_list_holder_cross_tu in run_test.py. Made from the source below
; with
;   clang --target=powerpc-unknown-linux-gnu -O1 -fno-discard-value-names -emit-llvm -S
;
; typedef __builtin_va_list va_list;
;
; struct holder
; {
;     va_list* list;
; };
;
; void copies_into_holder_cross_tu(struct holder* into, va_list from)
; {
;     __builtin_va_copy(*into->list, from);
; }

; ModuleID = 'cross-tu-uninitialized-va-list-holder-def.c'
source_filename = "cross-tu-uninitialized-va-list-holder-def.c"
target datalayout = "E-m:e-p:32:32-Fn32-i64:64-n32"
target triple = "powerpc-unknown-linux-gnu"

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local void @copies_into_holder_cross_tu(ptr nocapture noundef readonly %into, ptr noundef %from) local_unnamed_addr #0 {
entry:
  %0 = load ptr, ptr %into, align 4, !tbaa !5
  tail call void @llvm.va_copy.p0(ptr %0, ptr %from)
  ret void
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_copy.p0(ptr, ptr) #1

attributes #0 = { mustprogress nofree norecurse nosync nounwind willreturn uwtable "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="ppc" "target-features"="-aix-shared-lib-tls-model-opt,-aix-small-local-dynamic-tls,-aix-small-local-exec-tls,-altivec,-bpermd,-crbits,-crypto,-direct-move,-extdiv,-htm,-isa-v206-instructions,-isa-v207-instructions,-isa-v30-instructions,-power8-vector,-power9-vector,-privileged,-quadword-atomics,-rop-protect,-spe,-vsx" }
attributes #1 = { mustprogress nocallback nofree nosync nounwind willreturn }

!llvm.module.flags = !{!0, !1, !2, !3}
!llvm.ident = !{!4}

!0 = !{i32 1, !"wchar_size", i32 4}
!1 = !{i32 8, !"PIC Level", i32 2}
!2 = !{i32 7, !"PIE Level", i32 2}
!3 = !{i32 7, !"uwtable", i32 2}
!4 = !{!"Homebrew clang version 20.1.2"}
!5 = !{!6, !7, i64 0}
!6 = !{!"holder", !7, i64 0}
!7 = !{!"p1 _ZTS13__va_list_tag", !8, i64 0}
!8 = !{!"any pointer", !9, i64 0}
!9 = !{!"omnipotent char", !10, i64 0}
!10 = !{!"Simple C/C++ TBAA"}
