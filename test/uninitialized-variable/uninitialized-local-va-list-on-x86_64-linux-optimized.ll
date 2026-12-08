; SPDX-License-Identifier: Apache-2.0
; The source of uninitialized-local-va-list-on-arm64-darwin-optimized.ll compiled for x86_64
; Linux, where a va_list is an array of one structure of 24 bytes. Read by
; check_uninitialized_va_list_on_targets in run_test.py. Made with
;   clang --target=x86_64-unknown-linux-gnu -O1 -fno-discard-value-names -emit-llvm -S

; ModuleID = 'uninitialized-local-va-list-optimized.c'
source_filename = "uninitialized-local-va-list-optimized.c"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.inner_list = type { i32, [1 x %struct.__va_list_tag], i32 }
%struct.__va_list_tag = type { i32, i32, ptr, ptr }
%struct.leading_list = type { [1 x %struct.__va_list_tag], i32 }

; Function Attrs: nofree nounwind uwtable
define dso_local void @logs_through_inner_list(ptr nocapture noundef readonly %format, ...) local_unnamed_addr #0 {
entry:
  %line = alloca [64 x i8], align 16
  %context = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 64, ptr nonnull %line) #7
  call void @llvm.lifetime.start.p0(i64 40, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %call = call i32 @vsnprintf(ptr noundef nonnull %line, i64 noundef 64, ptr noundef %format, ptr noundef nonnull %arguments) #7
  call void @llvm.va_end.p0(ptr %arguments)
  %call7 = call i32 @puts(ptr noundef nonnull dereferenceable(1) %line)
  call void @llvm.lifetime.end.p0(i64 40, ptr nonnull %context) #7
  call void @llvm.lifetime.end.p0(i64 64, ptr nonnull %line) #7
  ret void
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_start.p0(ptr) #2

; Function Attrs: nofree nounwind
declare noundef i32 @vsnprintf(ptr nocapture noundef, i64 noundef, ptr nocapture noundef readonly, ptr noundef) local_unnamed_addr #3

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_end.p0(ptr) #2

; Function Attrs: nofree nounwind
declare noundef i32 @puts(ptr nocapture noundef readonly) local_unnamed_addr #3

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: nofree nounwind uwtable
define dso_local i32 @reads_past_leading_list(ptr nocapture noundef readonly %format, ...) local_unnamed_addr #0 {
entry:
  %line = alloca [64 x i8], align 16
  %context = alloca %struct.leading_list, align 8
  call void @llvm.lifetime.start.p0(i64 64, ptr nonnull %line) #7
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %context) #7
  call void @llvm.va_start.p0(ptr nonnull %context)
  %call = call i32 @vsnprintf(ptr noundef nonnull %line, i64 noundef 64, ptr noundef %format, ptr noundef nonnull %context) #7
  call void @llvm.va_end.p0(ptr %context)
  %call7 = call i32 @puts(ptr noundef nonnull dereferenceable(1) %line)
  %count = getelementptr inbounds nuw i8, ptr %context, i64 24
  %0 = load i32, ptr %count, align 8, !tbaa !5
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %context) #7
  call void @llvm.lifetime.end.p0(i64 64, ptr nonnull %line) #7
  ret i32 %0
}

; Function Attrs: nofree nounwind uwtable
define dso_local i32 @reads_past_inner_list(ptr nocapture noundef readonly %format, ...) local_unnamed_addr #0 {
entry:
  %line = alloca [64 x i8], align 16
  %context = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 64, ptr nonnull %line) #7
  call void @llvm.lifetime.start.p0(i64 40, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %call = call i32 @vsnprintf(ptr noundef nonnull %line, i64 noundef 64, ptr noundef %format, ptr noundef nonnull %arguments) #7
  call void @llvm.va_end.p0(ptr %arguments)
  %call7 = call i32 @puts(ptr noundef nonnull dereferenceable(1) %line)
  %after = getelementptr inbounds nuw i8, ptr %context, i64 32
  %0 = load i32, ptr %after, align 8, !tbaa !10
  call void @llvm.lifetime.end.p0(i64 40, ptr nonnull %context) #7
  call void @llvm.lifetime.end.p0(i64 64, ptr nonnull %line) #7
  ret i32 %0
}

; Function Attrs: nofree nounwind uwtable
define dso_local i32 @reads_past_second_inner_list(ptr nocapture noundef readonly %format, ...) local_unnamed_addr #0 {
entry:
  %line = alloca [64 x i8], align 16
  %contexts = alloca [2 x %struct.inner_list], align 16
  call void @llvm.lifetime.start.p0(i64 64, ptr nonnull %line) #7
  call void @llvm.lifetime.start.p0(i64 80, ptr nonnull %contexts) #7
  %arguments = getelementptr inbounds nuw i8, ptr %contexts, i64 48
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %call = call i32 @vsnprintf(ptr noundef nonnull %line, i64 noundef 64, ptr noundef %format, ptr noundef nonnull %arguments) #7
  call void @llvm.va_end.p0(ptr %arguments)
  %call9 = call i32 @puts(ptr noundef nonnull dereferenceable(1) %line)
  %after = getelementptr inbounds nuw i8, ptr %contexts, i64 72
  %0 = load i32, ptr %after, align 8, !tbaa !10
  call void @llvm.lifetime.end.p0(i64 80, ptr nonnull %contexts) #7
  call void @llvm.lifetime.end.p0(i64 64, ptr nonnull %line) #7
  ret i32 %0
}

; Function Attrs: nofree norecurse nosync nounwind uwtable
define dso_local i32 @sums_inner_list(i32 noundef %count, ...) local_unnamed_addr #4 {
entry:
  %context = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 40, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %cmp7 = icmp sgt i32 %count, 0
  br i1 %cmp7, label %for.body.lr.ph, label %for.cond.cleanup

for.body.lr.ph:                                   ; preds = %entry
  %arguments.promoted = load i32, ptr %arguments, align 8
  %overflow_arg_area_p = getelementptr inbounds nuw i8, ptr %context, i64 16
  %0 = getelementptr inbounds nuw i8, ptr %context, i64 24
  %reg_save_area = load ptr, ptr %0, align 8
  %overflow_arg_area_p.promoted = load ptr, ptr %overflow_arg_area_p, align 8
  br label %for.body

for.cond.cleanup:                                 ; preds = %vaarg.end, %entry
  %total.0.lcssa = phi i32 [ 0, %entry ], [ %add, %vaarg.end ]
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 40, ptr nonnull %context) #7
  ret i32 %total.0.lcssa

for.body:                                         ; preds = %for.body.lr.ph, %vaarg.end
  %overflow_arg_area.next11 = phi ptr [ %overflow_arg_area_p.promoted, %for.body.lr.ph ], [ %overflow_arg_area.next10, %vaarg.end ]
  %i.09 = phi i32 [ 0, %for.body.lr.ph ], [ %inc, %vaarg.end ]
  %total.08 = phi i32 [ 0, %for.body.lr.ph ], [ %add, %vaarg.end ]
  %1 = phi i32 [ %arguments.promoted, %for.body.lr.ph ], [ %5, %vaarg.end ]
  %fits_in_gp = icmp ult i32 %1, 41
  br i1 %fits_in_gp, label %vaarg.in_reg, label %vaarg.in_mem

vaarg.in_reg:                                     ; preds = %for.body
  %2 = zext nneg i32 %1 to i64
  %3 = getelementptr i8, ptr %reg_save_area, i64 %2
  %4 = add nuw nsw i32 %1, 8
  store i32 %4, ptr %arguments, align 8
  br label %vaarg.end

vaarg.in_mem:                                     ; preds = %for.body
  %overflow_arg_area.next = getelementptr i8, ptr %overflow_arg_area.next11, i64 8
  store ptr %overflow_arg_area.next, ptr %overflow_arg_area_p, align 8
  br label %vaarg.end

vaarg.end:                                        ; preds = %vaarg.in_mem, %vaarg.in_reg
  %overflow_arg_area.next10 = phi ptr [ %overflow_arg_area.next11, %vaarg.in_reg ], [ %overflow_arg_area.next, %vaarg.in_mem ]
  %5 = phi i32 [ %4, %vaarg.in_reg ], [ %1, %vaarg.in_mem ]
  %vaarg.addr = phi ptr [ %3, %vaarg.in_reg ], [ %overflow_arg_area.next11, %vaarg.in_mem ]
  %6 = load i32, ptr %vaarg.addr, align 4, !tbaa !12
  %add = add nsw i32 %6, %total.08
  %inc = add nuw nsw i32 %i.09, 1
  %exitcond.not = icmp eq i32 %inc, %count
  br i1 %exitcond.not, label %for.cond.cleanup, label %for.body, !llvm.loop !13
}

; Function Attrs: mustprogress nofree norecurse noreturn nosync nounwind willreturn memory(none) uwtable
define dso_local noundef i32 @reads_inner_list_before_start(i32 noundef %count, ...) local_unnamed_addr #5 {
entry:
  unreachable
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn uwtable
define dso_local i32 @reads_assigned_inner_list(ptr noundef %from) local_unnamed_addr #6 {
entry:
  %context = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 40, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_copy.p0(ptr nonnull %arguments, ptr %from)
  %gp_offset = load i32, ptr %arguments, align 8
  %fits_in_gp = icmp ult i32 %gp_offset, 41
  br i1 %fits_in_gp, label %vaarg.in_reg, label %vaarg.in_mem

vaarg.in_reg:                                     ; preds = %entry
  %0 = getelementptr inbounds nuw i8, ptr %context, i64 24
  %reg_save_area = load ptr, ptr %0, align 8
  %1 = zext nneg i32 %gp_offset to i64
  %2 = getelementptr i8, ptr %reg_save_area, i64 %1
  %3 = add nuw nsw i32 %gp_offset, 8
  store i32 %3, ptr %arguments, align 8
  br label %vaarg.end

vaarg.in_mem:                                     ; preds = %entry
  %overflow_arg_area_p = getelementptr inbounds nuw i8, ptr %context, i64 16
  %overflow_arg_area = load ptr, ptr %overflow_arg_area_p, align 8
  %overflow_arg_area.next = getelementptr i8, ptr %overflow_arg_area, i64 8
  store ptr %overflow_arg_area.next, ptr %overflow_arg_area_p, align 8
  br label %vaarg.end

vaarg.end:                                        ; preds = %vaarg.in_mem, %vaarg.in_reg
  %vaarg.addr = phi ptr [ %2, %vaarg.in_reg ], [ %overflow_arg_area, %vaarg.in_mem ]
  %4 = load i32, ptr %vaarg.addr, align 4, !tbaa !12
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 40, ptr nonnull %context) #7
  ret i32 %4
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_copy.p0(ptr, ptr) #2

attributes #0 = { nofree nounwind uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #1 = { mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { mustprogress nocallback nofree nosync nounwind willreturn }
attributes #3 = { nofree nounwind "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #4 = { nofree norecurse nosync nounwind uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #5 = { mustprogress nofree norecurse noreturn nosync nounwind willreturn memory(none) uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #6 = { mustprogress nofree norecurse nosync nounwind willreturn uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #7 = { nounwind }

!llvm.module.flags = !{!0, !1, !2, !3}
!llvm.ident = !{!4}

!0 = !{i32 1, !"wchar_size", i32 4}
!1 = !{i32 8, !"PIC Level", i32 2}
!2 = !{i32 7, !"PIE Level", i32 2}
!3 = !{i32 7, !"uwtable", i32 2}
!4 = !{!"Homebrew clang version 20.1.2"}
!5 = !{!6, !9, i64 24}
!6 = !{!"leading_list", !7, i64 0, !9, i64 24}
!7 = !{!"omnipotent char", !8, i64 0}
!8 = !{!"Simple C/C++ TBAA"}
!9 = !{!"int", !7, i64 0}
!10 = !{!11, !9, i64 32}
!11 = !{!"inner_list", !9, i64 0, !7, i64 8, !9, i64 32}
!12 = !{!9, !9, i64 0}
!13 = distinct !{!13, !14, !15}
!14 = !{!"llvm.loop.mustprogress"}
!15 = !{!"llvm.loop.unroll.disable"}
