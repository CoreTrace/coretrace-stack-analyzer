; SPDX-License-Identifier: Apache-2.0
; Functions of the Win64 convention (ms_abi) on x86_64 Linux, in optimized IR without debug
; information: their va_list is one pointer, not the 24 bytes of System V. Read by
; check_uninitialized_va_list_on_targets in run_test.py. Made from the source below with
;   clang --target=x86_64-unknown-linux-gnu -O1 -fno-discard-value-names -emit-llvm -S
;
; typedef __builtin_ms_va_list ms_va_list;
;
; struct inner_list
; {
;     int before;
;     ms_va_list arguments;
;     int after;
; };
;
; __attribute__((ms_abi)) int sums_inner_list(int count, ...)
; {
;     struct inner_list context;
;     __builtin_ms_va_start(context.arguments, count);
;     int total = 0;
;     for (int i = 0; i < count; ++i)
;         total += __builtin_va_arg(context.arguments, int);
;     __builtin_ms_va_end(context.arguments);
;     return total;
; }
;
; __attribute__((ms_abi)) int copies_inner_list(int count, ...)
; {
;     struct inner_list context;
;     struct inner_list copy;
;     __builtin_ms_va_start(context.arguments, count);
;     __builtin_ms_va_copy(copy.arguments, context.arguments);
;     int first = __builtin_va_arg(copy.arguments, int);
;     __builtin_ms_va_end(copy.arguments);
;     __builtin_ms_va_end(context.arguments);
;     return first;
; }
;
; __attribute__((ms_abi)) int reads_past_inner_list(int count, ...)
; {
;     struct inner_list context;
;     __builtin_ms_va_start(context.arguments, count);
;     int first = __builtin_va_arg(context.arguments, int);
;     __builtin_ms_va_end(context.arguments);
;     return first + context.after;
; }

; ModuleID = 'uninitialized-local-va-list-ms-abi.c'
source_filename = "uninitialized-local-va-list-ms-abi.c"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.inner_list = type { i32, ptr, i32 }

; Function Attrs: nofree norecurse nosync nounwind uwtable
define dso_local win64cc i32 @sums_inner_list(i32 noundef %count, ...) local_unnamed_addr #0 {
entry:
  %context = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 24, ptr nonnull %context) #4
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %cmp6 = icmp sgt i32 %count, 0
  br i1 %cmp6, label %for.body.preheader, label %for.cond.cleanup

for.body.preheader:                               ; preds = %entry
  %arguments.promoted = load ptr, ptr %arguments, align 8
  br label %for.body

for.cond.cleanup:                                 ; preds = %for.body, %entry
  %total.0.lcssa = phi i32 [ 0, %entry ], [ %add, %for.body ]
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 24, ptr nonnull %context) #4
  ret i32 %total.0.lcssa

for.body:                                         ; preds = %for.body.preheader, %for.body
  %i.09 = phi i32 [ %inc, %for.body ], [ 0, %for.body.preheader ]
  %total.08 = phi i32 [ %add, %for.body ], [ 0, %for.body.preheader ]
  %argp.next57 = phi ptr [ %argp.next, %for.body ], [ %arguments.promoted, %for.body.preheader ]
  %argp.next = getelementptr inbounds nuw i8, ptr %argp.next57, i64 8
  store ptr %argp.next, ptr %arguments, align 8
  %0 = load i32, ptr %argp.next57, align 8, !tbaa !5
  %add = add nsw i32 %0, %total.08
  %inc = add nuw nsw i32 %i.09, 1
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

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local win64cc i32 @copies_inner_list(i32 noundef %count, ...) local_unnamed_addr #3 {
entry:
  %context = alloca %struct.inner_list, align 8
  %copy = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 24, ptr nonnull %context) #4
  call void @llvm.lifetime.start.p0(i64 24, ptr nonnull %copy) #4
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %arguments1 = getelementptr inbounds nuw i8, ptr %copy, i64 8
  %ap.val = load ptr, ptr %arguments, align 8
  %argp.next = getelementptr inbounds nuw i8, ptr %ap.val, i64 8
  store ptr %argp.next, ptr %arguments1, align 8
  %0 = load i32, ptr %ap.val, align 8, !tbaa !5
  call void @llvm.va_end.p0(ptr %arguments1)
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 24, ptr nonnull %copy) #4
  call void @llvm.lifetime.end.p0(i64 24, ptr nonnull %context) #4
  ret i32 %0
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local win64cc i32 @reads_past_inner_list(i32 noundef %count, ...) local_unnamed_addr #3 {
entry:
  %context = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 24, ptr nonnull %context) #4
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %argp.cur = load ptr, ptr %arguments, align 8
  %argp.next = getelementptr inbounds nuw i8, ptr %argp.cur, i64 8
  store ptr %argp.next, ptr %arguments, align 8
  %0 = load i32, ptr %argp.cur, align 8, !tbaa !5
  call void @llvm.va_end.p0(ptr %arguments)
  %after = getelementptr inbounds nuw i8, ptr %context, i64 16
  %1 = load i32, ptr %after, align 8, !tbaa !12
  %add = add nsw i32 %1, %0
  call void @llvm.lifetime.end.p0(i64 24, ptr nonnull %context) #4
  ret i32 %add
}

attributes #0 = { nofree norecurse nosync nounwind uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #1 = { mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { mustprogress nocallback nofree nosync nounwind willreturn }
attributes #3 = { mustprogress nofree norecurse nosync nounwind willreturn uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #4 = { nounwind }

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
!12 = !{!13, !6, i64 16}
!13 = !{!"inner_list", !6, i64 0, !14, i64 8, !6, i64 16}
!14 = !{!"p1 omnipotent char", !15, i64 0}
!15 = !{!"any pointer", !7, i64 0}
