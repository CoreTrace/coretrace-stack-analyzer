; SPDX-License-Identifier: Apache-2.0
; Variadic functions on 32-bit PowerPC Linux, in optimized IR without debug information. Their
; va_list is an array of one structure of 12 bytes: two counts of one byte, two reserved bytes
; that va_start leaves as they are, then two pointers. Read by
; check_uninitialized_va_list_on_targets in run_test.py. Made from the source below with
;   clang --target=powerpc-unknown-linux-gnu -O1 -fno-discard-value-names -emit-llvm -S
;
; typedef __builtin_va_list va_list;
;
; struct inner_list
; {
;     int before;
;     va_list arguments;
;     int after;
; };
;
; struct holder
; {
;     va_list* list;
; };
;
; int sums(int count, ...)
; {
;     va_list arguments;
;     __builtin_va_start(arguments, count);
;     int total = 0;
;     for (int i = 0; i < count; ++i)
;         total += __builtin_va_arg(arguments, int);
;     __builtin_va_end(arguments);
;     return total;
; }
;
; double sums_doubles(int count, ...)
; {
;     va_list arguments;
;     __builtin_va_start(arguments, count);
;     double total = 0;
;     for (int i = 0; i < count; ++i)
;         total += __builtin_va_arg(arguments, double);
;     __builtin_va_end(arguments);
;     return total;
; }
;
; int sums_twice(int count, ...)
; {
;     va_list arguments;
;     va_list again;
;     __builtin_va_start(arguments, count);
;     __builtin_va_copy(again, arguments);
;     int total = __builtin_va_arg(arguments, int) + __builtin_va_arg(again, int);
;     __builtin_va_end(again);
;     __builtin_va_end(arguments);
;     return total;
; }
;
; int sums_inner_list(int count, ...)
; {
;     struct inner_list context;
;     __builtin_va_start(context.arguments, count);
;     int total = 0;
;     for (int i = 0; i < count; ++i)
;         total += __builtin_va_arg(context.arguments, int);
;     __builtin_va_end(context.arguments);
;     return total;
; }
;
; unsigned short reads_reserved(int count, ...)
; {
;     va_list arguments;
;     __builtin_va_start(arguments, count);
;     unsigned short reserved = arguments[0].reserved;
;     __builtin_va_end(arguments);
;     return reserved;
; }
;
; unsigned short reads_copied_reserved(int count, ...)
; {
;     va_list arguments;
;     va_list again;
;     __builtin_va_start(arguments, count);
;     __builtin_va_copy(again, arguments);
;     unsigned short reserved = again[0].reserved;
;     __builtin_va_end(again);
;     __builtin_va_end(arguments);
;     return reserved;
; }
;
; unsigned short reads_copied_cleared_reserved(int count, ...)
; {
;     va_list arguments;
;     va_list again;
;     __builtin_memset(arguments, 0, sizeof(arguments));
;     __builtin_va_start(arguments, count);
;     __builtin_va_copy(again, arguments);
;     unsigned short reserved = again[0].reserved;
;     __builtin_va_end(again);
;     __builtin_va_end(arguments);
;     return reserved;
; }
;
; int reads_past_inner_list(int count, ...)
; {
;     struct inner_list context;
;     __builtin_va_start(context.arguments, count);
;     int first = __builtin_va_arg(context.arguments, int);
;     __builtin_va_end(context.arguments);
;     return first + context.after;
; }
;
; __attribute__((noinline)) void copies_into_holder(struct holder* into, va_list from)
; {
;     __builtin_va_copy(*into->list, from);
; }
;
; int reads_copy_through_holder(int count, ...)
; {
;     va_list arguments;
;     va_list again;
;     struct holder into = {&again};
;     __builtin_va_start(arguments, count);
;     copies_into_holder(&into, arguments);
;     int first = __builtin_va_arg(again, int);
;     __builtin_va_end(again);
;     __builtin_va_end(arguments);
;     return first;
; }
;
; unsigned short reads_reserved_through_holder(int count, ...)
; {
;     va_list arguments;
;     va_list again;
;     struct holder into = {&again};
;     __builtin_va_start(arguments, count);
;     copies_into_holder(&into, arguments);
;     unsigned short reserved = again[0].reserved;
;     __builtin_va_end(again);
;     __builtin_va_end(arguments);
;     return reserved;
; }

; ModuleID = 'uninitialized-local-va-list-on-powerpc.c'
source_filename = "uninitialized-local-va-list-on-powerpc.c"
target datalayout = "E-m:e-p:32:32-Fn32-i64:64-n32"
target triple = "powerpc-unknown-linux-gnu"

%struct.__va_list_tag = type { i8, i8, i16, ptr, ptr }
%struct.inner_list = type { i32, [1 x %struct.__va_list_tag], i32 }
%struct.holder = type { ptr }

; Function Attrs: nofree norecurse nosync nounwind uwtable
define dso_local i32 @sums(i32 noundef %count, ...) local_unnamed_addr #0 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %arguments) #7
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %cmp7 = icmp sgt i32 %count, 0
  br i1 %cmp7, label %for.body.lr.ph, label %for.cond.cleanup

for.body.lr.ph:                                   ; preds = %entry
  %arguments.promoted = load i8, ptr %arguments, align 4
  %0 = getelementptr inbounds nuw i8, ptr %arguments, i32 4
  %1 = getelementptr inbounds nuw i8, ptr %arguments, i32 8
  %2 = load ptr, ptr %1, align 4
  %.promoted = load ptr, ptr %0, align 4
  br label %for.body

for.cond.cleanup:                                 ; preds = %cont, %entry
  %total.0.lcssa = phi i32 [ 0, %entry ], [ %add, %cont ]
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %arguments) #7
  ret i32 %total.0.lcssa

for.body:                                         ; preds = %for.body.lr.ph, %cont
  %argp.cur12 = phi ptr [ %.promoted, %for.body.lr.ph ], [ %argp.cur11, %cont ]
  %i.010 = phi i32 [ 0, %for.body.lr.ph ], [ %inc, %cont ]
  %total.09 = phi i32 [ 0, %for.body.lr.ph ], [ %add, %cont ]
  %numUsedRegs58 = phi i8 [ %arguments.promoted, %for.body.lr.ph ], [ %numUsedRegs6, %cont ]
  %cond = icmp ult i8 %numUsedRegs58, 8
  br i1 %cond, label %using_regs, label %using_overflow

using_regs:                                       ; preds = %for.body
  %3 = shl nuw nsw i8 %numUsedRegs58, 2
  %4 = zext nneg i8 %3 to i32
  %5 = getelementptr inbounds nuw i8, ptr %2, i32 %4
  %6 = add nuw nsw i8 %numUsedRegs58, 1
  store i8 %6, ptr %arguments, align 4
  br label %cont

using_overflow:                                   ; preds = %for.body
  store i8 8, ptr %arguments, align 4
  %7 = getelementptr inbounds nuw i8, ptr %argp.cur12, i32 4
  store ptr %7, ptr %0, align 4
  br label %cont

cont:                                             ; preds = %using_overflow, %using_regs
  %argp.cur11 = phi ptr [ %argp.cur12, %using_regs ], [ %7, %using_overflow ]
  %numUsedRegs6 = phi i8 [ %6, %using_regs ], [ 8, %using_overflow ]
  %vaarg.addr = phi ptr [ %5, %using_regs ], [ %argp.cur12, %using_overflow ]
  %8 = load i32, ptr %vaarg.addr, align 4, !tbaa !5
  %add = add nsw i32 %8, %total.09
  %inc = add nuw nsw i32 %i.010, 1
  %exitcond.not = icmp eq i32 %inc, %count
  br i1 %exitcond.not, label %for.cond.cleanup, label %for.body, !llvm.loop !9
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_start.p0(ptr) #2

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_end.p0(ptr) #2

; Function Attrs: nofree norecurse nosync nounwind uwtable
define dso_local double @sums_doubles(i32 noundef %count, ...) local_unnamed_addr #0 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %arguments) #7
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %cmp5 = icmp sgt i32 %count, 0
  br i1 %cmp5, label %for.body.lr.ph, label %for.cond.cleanup

for.body.lr.ph:                                   ; preds = %entry
  %fpr = getelementptr inbounds nuw i8, ptr %arguments, i32 1
  %0 = getelementptr inbounds nuw i8, ptr %arguments, i32 4
  %1 = getelementptr inbounds nuw i8, ptr %arguments, i32 8
  %2 = load ptr, ptr %1, align 4
  %3 = getelementptr inbounds nuw i8, ptr %2, i32 32
  %fpr.promoted = load i8, ptr %fpr, align 1
  %.promoted = load ptr, ptr %0, align 4
  br label %for.body

for.cond.cleanup:                                 ; preds = %cont, %entry
  %total.0.lcssa = phi double [ 0.000000e+00, %entry ], [ %add, %cont ]
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %arguments) #7
  ret double %total.0.lcssa

for.body:                                         ; preds = %for.body.lr.ph, %cont
  %argp.cur11 = phi ptr [ %.promoted, %for.body.lr.ph ], [ %argp.cur10, %cont ]
  %numUsedRegs8 = phi i8 [ %fpr.promoted, %for.body.lr.ph ], [ %numUsedRegs9, %cont ]
  %i.07 = phi i32 [ 0, %for.body.lr.ph ], [ %inc, %cont ]
  %total.06 = phi double [ 0.000000e+00, %for.body.lr.ph ], [ %add, %cont ]
  %cond = icmp ult i8 %numUsedRegs8, 8
  br i1 %cond, label %using_regs, label %using_overflow

using_regs:                                       ; preds = %for.body
  %4 = shl nuw nsw i8 %numUsedRegs8, 3
  %5 = zext nneg i8 %4 to i32
  %6 = getelementptr inbounds nuw i8, ptr %3, i32 %5
  %7 = add nuw nsw i8 %numUsedRegs8, 1
  store i8 %7, ptr %fpr, align 1
  br label %cont

using_overflow:                                   ; preds = %for.body
  store i8 8, ptr %fpr, align 1
  %8 = getelementptr inbounds nuw i8, ptr %argp.cur11, i32 7
  %argp.cur.aligned = call align 8 ptr @llvm.ptrmask.p0.i32(ptr nonnull %8, i32 -8)
  %9 = getelementptr inbounds nuw i8, ptr %argp.cur.aligned, i32 8
  store ptr %9, ptr %0, align 4
  br label %cont

cont:                                             ; preds = %using_overflow, %using_regs
  %argp.cur10 = phi ptr [ %argp.cur11, %using_regs ], [ %9, %using_overflow ]
  %numUsedRegs9 = phi i8 [ %7, %using_regs ], [ 8, %using_overflow ]
  %vaarg.addr = phi ptr [ %6, %using_regs ], [ %argp.cur.aligned, %using_overflow ]
  %10 = load double, ptr %vaarg.addr, align 8, !tbaa !12
  %add = fadd double %total.06, %10
  %inc = add nuw nsw i32 %i.07, 1
  %exitcond.not = icmp eq i32 %inc, %count
  br i1 %exitcond.not, label %for.cond.cleanup, label %for.body, !llvm.loop !14
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind speculatable willreturn memory(none)
declare ptr @llvm.ptrmask.p0.i32(ptr, i32) #3

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local i32 @sums_twice(i32 noundef %count, ...) local_unnamed_addr #4 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 4
  %again = alloca [1 x %struct.__va_list_tag], align 4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %arguments) #7
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %again) #7
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  call void @llvm.va_copy.p0(ptr nonnull %again, ptr nonnull %arguments)
  %numUsedRegs = load i8, ptr %arguments, align 4
  %cond = icmp ult i8 %numUsedRegs, 8
  br i1 %cond, label %using_regs, label %using_overflow

using_regs:                                       ; preds = %entry
  %0 = getelementptr inbounds nuw i8, ptr %arguments, i32 8
  %1 = load ptr, ptr %0, align 4
  %2 = shl nuw nsw i8 %numUsedRegs, 2
  %3 = zext nneg i8 %2 to i32
  %4 = getelementptr inbounds nuw i8, ptr %1, i32 %3
  %5 = add nuw nsw i8 %numUsedRegs, 1
  store i8 %5, ptr %arguments, align 4
  br label %cont

using_overflow:                                   ; preds = %entry
  store i8 8, ptr %arguments, align 4
  %6 = getelementptr inbounds nuw i8, ptr %arguments, i32 4
  %argp.cur = load ptr, ptr %6, align 4
  %7 = getelementptr inbounds nuw i8, ptr %argp.cur, i32 4
  store ptr %7, ptr %6, align 4
  br label %cont

cont:                                             ; preds = %using_overflow, %using_regs
  %vaarg.addr = phi ptr [ %4, %using_regs ], [ %argp.cur, %using_overflow ]
  %8 = load i32, ptr %vaarg.addr, align 4, !tbaa !5
  %numUsedRegs6 = load i8, ptr %again, align 4
  %cond7 = icmp ult i8 %numUsedRegs6, 8
  br i1 %cond7, label %using_regs8, label %using_overflow9

using_regs8:                                      ; preds = %cont
  %9 = getelementptr inbounds nuw i8, ptr %again, i32 8
  %10 = load ptr, ptr %9, align 4
  %11 = shl nuw nsw i8 %numUsedRegs6, 2
  %12 = zext nneg i8 %11 to i32
  %13 = getelementptr inbounds nuw i8, ptr %10, i32 %12
  %14 = add nuw nsw i8 %numUsedRegs6, 1
  store i8 %14, ptr %again, align 4
  br label %cont11

using_overflow9:                                  ; preds = %cont
  store i8 8, ptr %again, align 4
  %15 = getelementptr inbounds nuw i8, ptr %again, i32 4
  %argp.cur10 = load ptr, ptr %15, align 4
  %16 = getelementptr inbounds nuw i8, ptr %argp.cur10, i32 4
  store ptr %16, ptr %15, align 4
  br label %cont11

cont11:                                           ; preds = %using_overflow9, %using_regs8
  %vaarg.addr12 = phi ptr [ %13, %using_regs8 ], [ %argp.cur10, %using_overflow9 ]
  %17 = load i32, ptr %vaarg.addr12, align 4, !tbaa !5
  %add = add nsw i32 %17, %8
  call void @llvm.va_end.p0(ptr %again)
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %again) #7
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %arguments) #7
  ret i32 %add
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_copy.p0(ptr, ptr) #2

; Function Attrs: nofree norecurse nosync nounwind uwtable
define dso_local i32 @sums_inner_list(i32 noundef %count, ...) local_unnamed_addr #0 {
entry:
  %context = alloca %struct.inner_list, align 4
  call void @llvm.lifetime.start.p0(i64 20, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i32 4
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %cmp7 = icmp sgt i32 %count, 0
  br i1 %cmp7, label %for.body.lr.ph, label %for.cond.cleanup

for.body.lr.ph:                                   ; preds = %entry
  %arguments.promoted = load i8, ptr %arguments, align 4
  %0 = getelementptr inbounds nuw i8, ptr %context, i32 8
  %1 = getelementptr inbounds nuw i8, ptr %context, i32 12
  %2 = load ptr, ptr %1, align 4
  %.promoted = load ptr, ptr %0, align 4
  br label %for.body

for.cond.cleanup:                                 ; preds = %cont, %entry
  %total.0.lcssa = phi i32 [ 0, %entry ], [ %add, %cont ]
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 20, ptr nonnull %context) #7
  ret i32 %total.0.lcssa

for.body:                                         ; preds = %for.body.lr.ph, %cont
  %3 = phi ptr [ %.promoted, %for.body.lr.ph ], [ %10, %cont ]
  %i.09 = phi i32 [ 0, %for.body.lr.ph ], [ %inc, %cont ]
  %total.08 = phi i32 [ 0, %for.body.lr.ph ], [ %add, %cont ]
  %4 = phi i8 [ %arguments.promoted, %for.body.lr.ph ], [ %11, %cont ]
  %cond = icmp ult i8 %4, 8
  br i1 %cond, label %using_regs, label %using_overflow

using_regs:                                       ; preds = %for.body
  %5 = shl nuw nsw i8 %4, 2
  %6 = zext nneg i8 %5 to i32
  %7 = getelementptr inbounds nuw i8, ptr %2, i32 %6
  %8 = add nuw nsw i8 %4, 1
  store i8 %8, ptr %arguments, align 4
  br label %cont

using_overflow:                                   ; preds = %for.body
  store i8 8, ptr %arguments, align 4
  %9 = getelementptr inbounds nuw i8, ptr %3, i32 4
  store ptr %9, ptr %0, align 4
  br label %cont

cont:                                             ; preds = %using_overflow, %using_regs
  %10 = phi ptr [ %3, %using_regs ], [ %9, %using_overflow ]
  %11 = phi i8 [ %8, %using_regs ], [ 8, %using_overflow ]
  %vaarg.addr = phi ptr [ %7, %using_regs ], [ %3, %using_overflow ]
  %12 = load i32, ptr %vaarg.addr, align 4, !tbaa !5
  %add = add nsw i32 %12, %total.08
  %inc = add nuw nsw i32 %i.09, 1
  %exitcond.not = icmp eq i32 %inc, %count
  br i1 %exitcond.not, label %for.cond.cleanup, label %for.body, !llvm.loop !15
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local zeroext i16 @reads_reserved(i32 noundef %count, ...) local_unnamed_addr #4 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %arguments) #7
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %reserved1 = getelementptr inbounds nuw i8, ptr %arguments, i32 2
  %0 = load i16, ptr %reserved1, align 2, !tbaa !16
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %arguments) #7
  ret i16 %0
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local zeroext i16 @reads_copied_reserved(i32 noundef %count, ...) local_unnamed_addr #4 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 4
  %again = alloca [1 x %struct.__va_list_tag], align 4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %arguments) #7
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %again) #7
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  call void @llvm.va_copy.p0(ptr nonnull %again, ptr nonnull %arguments)
  %reserved3 = getelementptr inbounds nuw i8, ptr %again, i32 2
  %0 = load i16, ptr %reserved3, align 2, !tbaa !16
  call void @llvm.va_end.p0(ptr %again)
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %again) #7
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %arguments) #7
  ret i16 %0
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local zeroext i16 @reads_copied_cleared_reserved(i32 noundef %count, ...) local_unnamed_addr #4 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 4
  %again = alloca [1 x %struct.__va_list_tag], align 4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %arguments) #7
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %again) #7
  call void @llvm.memset.p0.i32(ptr noundef nonnull align 4 dereferenceable(12) %arguments, i8 0, i32 12, i1 false)
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  call void @llvm.va_copy.p0(ptr nonnull %again, ptr nonnull %arguments)
  %reserved4 = getelementptr inbounds nuw i8, ptr %again, i32 2
  %0 = load i16, ptr %reserved4, align 2, !tbaa !16
  call void @llvm.va_end.p0(ptr %again)
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %again) #7
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %arguments) #7
  ret i16 %0
}

; Function Attrs: mustprogress nocallback nofree nounwind willreturn memory(argmem: write)
declare void @llvm.memset.p0.i32(ptr nocapture writeonly, i8, i32, i1 immarg) #5

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local i32 @reads_past_inner_list(i32 noundef %count, ...) local_unnamed_addr #4 {
entry:
  %context = alloca %struct.inner_list, align 4
  call void @llvm.lifetime.start.p0(i64 20, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i32 4
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %numUsedRegs = load i8, ptr %arguments, align 4
  %cond = icmp ult i8 %numUsedRegs, 8
  br i1 %cond, label %using_regs, label %using_overflow

using_regs:                                       ; preds = %entry
  %0 = getelementptr inbounds nuw i8, ptr %context, i32 12
  %1 = load ptr, ptr %0, align 4
  %2 = shl nuw nsw i8 %numUsedRegs, 2
  %3 = zext nneg i8 %2 to i32
  %4 = getelementptr inbounds nuw i8, ptr %1, i32 %3
  %5 = add nuw nsw i8 %numUsedRegs, 1
  store i8 %5, ptr %arguments, align 4
  br label %cont

using_overflow:                                   ; preds = %entry
  store i8 8, ptr %arguments, align 4
  %6 = getelementptr inbounds nuw i8, ptr %context, i32 8
  %argp.cur = load ptr, ptr %6, align 4
  %7 = getelementptr inbounds nuw i8, ptr %argp.cur, i32 4
  store ptr %7, ptr %6, align 4
  br label %cont

cont:                                             ; preds = %using_overflow, %using_regs
  %vaarg.addr = phi ptr [ %4, %using_regs ], [ %argp.cur, %using_overflow ]
  %8 = load i32, ptr %vaarg.addr, align 4, !tbaa !5
  call void @llvm.va_end.p0(ptr %arguments)
  %after = getelementptr inbounds nuw i8, ptr %context, i32 16
  %9 = load i32, ptr %after, align 4, !tbaa !20
  %add = add nsw i32 %9, %8
  call void @llvm.lifetime.end.p0(i64 20, ptr nonnull %context) #7
  ret i32 %add
}

; Function Attrs: mustprogress nofree noinline norecurse nosync nounwind willreturn uwtable
define dso_local void @copies_into_holder(ptr nocapture noundef readonly %into, ptr noundef %from) local_unnamed_addr #6 {
entry:
  %0 = load ptr, ptr %into, align 4, !tbaa !22
  tail call void @llvm.va_copy.p0(ptr %0, ptr %from)
  ret void
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local i32 @reads_copy_through_holder(i32 noundef %count, ...) local_unnamed_addr #4 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 4
  %again = alloca [1 x %struct.__va_list_tag], align 4
  %into = alloca %struct.holder, align 4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %arguments) #7
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %again) #7
  call void @llvm.lifetime.start.p0(i64 4, ptr nonnull %into) #7
  store ptr %again, ptr %into, align 4, !tbaa !22
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  call void @copies_into_holder(ptr noundef nonnull %into, ptr noundef nonnull %arguments)
  %numUsedRegs = load i8, ptr %again, align 4
  %cond = icmp ult i8 %numUsedRegs, 8
  br i1 %cond, label %using_regs, label %using_overflow

using_regs:                                       ; preds = %entry
  %0 = getelementptr inbounds nuw i8, ptr %again, i32 8
  %1 = load ptr, ptr %0, align 4
  %2 = shl nuw nsw i8 %numUsedRegs, 2
  %3 = zext nneg i8 %2 to i32
  %4 = getelementptr inbounds nuw i8, ptr %1, i32 %3
  %5 = add nuw nsw i8 %numUsedRegs, 1
  store i8 %5, ptr %again, align 4
  br label %cont

using_overflow:                                   ; preds = %entry
  store i8 8, ptr %again, align 4
  %6 = getelementptr inbounds nuw i8, ptr %again, i32 4
  %argp.cur = load ptr, ptr %6, align 4
  %7 = getelementptr inbounds nuw i8, ptr %argp.cur, i32 4
  store ptr %7, ptr %6, align 4
  br label %cont

cont:                                             ; preds = %using_overflow, %using_regs
  %vaarg.addr = phi ptr [ %4, %using_regs ], [ %argp.cur, %using_overflow ]
  %8 = load i32, ptr %vaarg.addr, align 4, !tbaa !5
  call void @llvm.va_end.p0(ptr %again)
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 4, ptr nonnull %into) #7
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %again) #7
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %arguments) #7
  ret i32 %8
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local zeroext i16 @reads_reserved_through_holder(i32 noundef %count, ...) local_unnamed_addr #4 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 4
  %again = alloca [1 x %struct.__va_list_tag], align 4
  %into = alloca %struct.holder, align 4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %arguments) #7
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %again) #7
  call void @llvm.lifetime.start.p0(i64 4, ptr nonnull %into) #7
  store ptr %again, ptr %into, align 4, !tbaa !22
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  call void @copies_into_holder(ptr noundef nonnull %into, ptr noundef nonnull %arguments)
  %reserved2 = getelementptr inbounds nuw i8, ptr %again, i32 2
  %0 = load i16, ptr %reserved2, align 2, !tbaa !16
  call void @llvm.va_end.p0(ptr %again)
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 4, ptr nonnull %into) #7
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %again) #7
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %arguments) #7
  ret i16 %0
}

attributes #0 = { nofree norecurse nosync nounwind uwtable "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="ppc" "target-features"="-aix-shared-lib-tls-model-opt,-aix-small-local-dynamic-tls,-aix-small-local-exec-tls,-altivec,-bpermd,-crbits,-crypto,-direct-move,-extdiv,-htm,-isa-v206-instructions,-isa-v207-instructions,-isa-v30-instructions,-power8-vector,-power9-vector,-privileged,-quadword-atomics,-rop-protect,-spe,-vsx" }
attributes #1 = { mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { mustprogress nocallback nofree nosync nounwind willreturn }
attributes #3 = { mustprogress nocallback nofree nosync nounwind speculatable willreturn memory(none) }
attributes #4 = { mustprogress nofree norecurse nosync nounwind willreturn uwtable "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="ppc" "target-features"="-aix-shared-lib-tls-model-opt,-aix-small-local-dynamic-tls,-aix-small-local-exec-tls,-altivec,-bpermd,-crbits,-crypto,-direct-move,-extdiv,-htm,-isa-v206-instructions,-isa-v207-instructions,-isa-v30-instructions,-power8-vector,-power9-vector,-privileged,-quadword-atomics,-rop-protect,-spe,-vsx" }
attributes #5 = { mustprogress nocallback nofree nounwind willreturn memory(argmem: write) }
attributes #6 = { mustprogress nofree noinline norecurse nosync nounwind willreturn uwtable "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="ppc" "target-features"="-aix-shared-lib-tls-model-opt,-aix-small-local-dynamic-tls,-aix-small-local-exec-tls,-altivec,-bpermd,-crbits,-crypto,-direct-move,-extdiv,-htm,-isa-v206-instructions,-isa-v207-instructions,-isa-v30-instructions,-power8-vector,-power9-vector,-privileged,-quadword-atomics,-rop-protect,-spe,-vsx" }
attributes #7 = { nounwind }

!llvm.module.flags = !{!0, !1, !2, !3}
!llvm.ident = !{!4}

!0 = !{i32 1, !"wchar_size", i32 4}
!1 = !{i32 8, !"PIC Level", i32 2}
!2 = !{i32 7, !"PIE Level", i32 2}
!3 = !{i32 7, !"uwtable", i32 2}
!4 = !{!"Homebrew clang version 20.1.2"}
!5 = !{!6, !6, i64 0}
!6 = !{!"int", !7, i64 0}
!7 = !{!"omnipotent char", !8, i64 0}
!8 = !{!"Simple C/C++ TBAA"}
!9 = distinct !{!9, !10, !11}
!10 = !{!"llvm.loop.mustprogress"}
!11 = !{!"llvm.loop.unroll.disable"}
!12 = !{!13, !13, i64 0}
!13 = !{!"double", !7, i64 0}
!14 = distinct !{!14, !10, !11}
!15 = distinct !{!15, !10, !11}
!16 = !{!17, !18, i64 2}
!17 = !{!"__va_list_tag", !7, i64 0, !7, i64 1, !18, i64 2, !19, i64 4, !19, i64 8}
!18 = !{!"short", !7, i64 0}
!19 = !{!"any pointer", !7, i64 0}
!20 = !{!21, !6, i64 16}
!21 = !{!"inner_list", !6, i64 0, !7, i64 4, !6, i64 16}
!22 = !{!23, !24, i64 0}
!23 = !{!"holder", !24, i64 0}
!24 = !{!"p1 _ZTS13__va_list_tag", !19, i64 0}
