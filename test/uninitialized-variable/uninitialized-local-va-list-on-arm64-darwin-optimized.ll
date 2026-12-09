; SPDX-License-Identifier: Apache-2.0
; Variadic functions in IR optimized for arm64-apple-macosx, without debug information: the
; address of a va_list inside a structure is an offset in bytes, which tells nothing of its
; size. Read by check_uninitialized_va_list_on_targets in run_test.py with
; uninitialized-local-va-list-on-x86_64-linux-optimized.ll. Made from the source below with
;   clang --target=arm64-apple-macosx15.0.0 -O1 -fno-discard-value-names -emit-llvm -S
;
; typedef __builtin_va_list va_list;
; int vsnprintf(char* out, unsigned long size, const char* format, va_list arguments);
; int puts(const char* text);
;
; struct leading_list
; {
;     va_list arguments;
;     int count;
; };
;
; struct inner_list
; {
;     int before;
;     va_list arguments;
;     int after;
; };
;
; void logs_through_inner_list(const char* format, ...)
; {
;     char line[64];
;     struct inner_list context;
;     __builtin_va_start(context.arguments, format);
;     vsnprintf(line, sizeof(line), format, context.arguments);
;     __builtin_va_end(context.arguments);
;     puts(line);
; }
;
; int reads_past_leading_list(const char* format, ...)
; {
;     char line[64];
;     struct leading_list context;
;     __builtin_va_start(context.arguments, format);
;     vsnprintf(line, sizeof(line), format, context.arguments);
;     __builtin_va_end(context.arguments);
;     puts(line);
;     return context.count;
; }
;
; int reads_past_inner_list(const char* format, ...)
; {
;     char line[64];
;     struct inner_list context;
;     __builtin_va_start(context.arguments, format);
;     vsnprintf(line, sizeof(line), format, context.arguments);
;     __builtin_va_end(context.arguments);
;     puts(line);
;     return context.after;
; }
;
; int reads_past_second_inner_list(const char* format, ...)
; {
;     char line[64];
;     struct inner_list contexts[2];
;     __builtin_va_start(contexts[1].arguments, format);
;     vsnprintf(line, sizeof(line), format, contexts[1].arguments);
;     __builtin_va_end(contexts[1].arguments);
;     puts(line);
;     return contexts[1].after;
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
; int reads_inner_list_before_start(int count, ...)
; {
;     struct inner_list context;
;     int first = __builtin_va_arg(context.arguments, int);
;     __builtin_va_start(context.arguments, count);
;     __builtin_va_end(context.arguments);
;     return first;
; }
;
; int reads_assigned_inner_list(va_list from)
; {
;     struct inner_list context;
;     __builtin_va_copy(context.arguments, from);
;     int first = __builtin_va_arg(context.arguments, int);
;     __builtin_va_end(context.arguments);
;     return first;
; }

; ModuleID = 'uninitialized-local-va-list-optimized.c'
source_filename = "uninitialized-local-va-list-optimized.c"
target datalayout = "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "arm64-apple-macosx15.0.0"

%struct.inner_list = type { i32, ptr, i32 }
%struct.leading_list = type { ptr, i32 }

; Function Attrs: nofree nounwind ssp uwtable(sync)
define void @logs_through_inner_list(ptr nocapture noundef readonly %format, ...) local_unnamed_addr #0 {
entry:
  %line = alloca [64 x i8], align 1
  %context = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 64, ptr nonnull %line) #7
  call void @llvm.lifetime.start.p0(i64 24, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %0 = load ptr, ptr %arguments, align 8, !tbaa !6
  %call = call i32 @vsnprintf(ptr noundef nonnull %line, i64 noundef 64, ptr noundef %format, ptr noundef %0) #7
  call void @llvm.va_end.p0(ptr %arguments)
  %call4 = call i32 @puts(ptr noundef nonnull dereferenceable(1) %line)
  call void @llvm.lifetime.end.p0(i64 24, ptr nonnull %context) #7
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

; Function Attrs: nofree nounwind ssp uwtable(sync)
define i32 @reads_past_leading_list(ptr nocapture noundef readonly %format, ...) local_unnamed_addr #0 {
entry:
  %line = alloca [64 x i8], align 1
  %context = alloca %struct.leading_list, align 8
  call void @llvm.lifetime.start.p0(i64 64, ptr nonnull %line) #7
  call void @llvm.lifetime.start.p0(i64 16, ptr nonnull %context) #7
  call void @llvm.va_start.p0(ptr nonnull %context)
  %0 = load ptr, ptr %context, align 8, !tbaa !13
  %call = call i32 @vsnprintf(ptr noundef nonnull %line, i64 noundef 64, ptr noundef %format, ptr noundef %0) #7
  call void @llvm.va_end.p0(ptr %context)
  %call4 = call i32 @puts(ptr noundef nonnull dereferenceable(1) %line)
  %count = getelementptr inbounds nuw i8, ptr %context, i64 8
  %1 = load i32, ptr %count, align 8, !tbaa !15
  call void @llvm.lifetime.end.p0(i64 16, ptr nonnull %context) #7
  call void @llvm.lifetime.end.p0(i64 64, ptr nonnull %line) #7
  ret i32 %1
}

; Function Attrs: nofree nounwind ssp uwtable(sync)
define i32 @reads_past_inner_list(ptr nocapture noundef readonly %format, ...) local_unnamed_addr #0 {
entry:
  %line = alloca [64 x i8], align 1
  %context = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 64, ptr nonnull %line) #7
  call void @llvm.lifetime.start.p0(i64 24, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %0 = load ptr, ptr %arguments, align 8, !tbaa !6
  %call = call i32 @vsnprintf(ptr noundef nonnull %line, i64 noundef 64, ptr noundef %format, ptr noundef %0) #7
  call void @llvm.va_end.p0(ptr %arguments)
  %call4 = call i32 @puts(ptr noundef nonnull dereferenceable(1) %line)
  %after = getelementptr inbounds nuw i8, ptr %context, i64 16
  %1 = load i32, ptr %after, align 8, !tbaa !16
  call void @llvm.lifetime.end.p0(i64 24, ptr nonnull %context) #7
  call void @llvm.lifetime.end.p0(i64 64, ptr nonnull %line) #7
  ret i32 %1
}

; Function Attrs: nofree nounwind ssp uwtable(sync)
define i32 @reads_past_second_inner_list(ptr nocapture noundef readonly %format, ...) local_unnamed_addr #0 {
entry:
  %line = alloca [64 x i8], align 1
  %contexts = alloca [2 x %struct.inner_list], align 8
  call void @llvm.lifetime.start.p0(i64 64, ptr nonnull %line) #7
  call void @llvm.lifetime.start.p0(i64 48, ptr nonnull %contexts) #7
  %arguments = getelementptr inbounds nuw i8, ptr %contexts, i64 32
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %0 = load ptr, ptr %arguments, align 8, !tbaa !6
  %call = call i32 @vsnprintf(ptr noundef nonnull %line, i64 noundef 64, ptr noundef %format, ptr noundef %0) #7
  call void @llvm.va_end.p0(ptr %arguments)
  %call6 = call i32 @puts(ptr noundef nonnull dereferenceable(1) %line)
  %after = getelementptr inbounds nuw i8, ptr %contexts, i64 40
  %1 = load i32, ptr %after, align 8, !tbaa !16
  call void @llvm.lifetime.end.p0(i64 48, ptr nonnull %contexts) #7
  call void @llvm.lifetime.end.p0(i64 64, ptr nonnull %line) #7
  ret i32 %1
}

; Function Attrs: nofree norecurse nosync nounwind ssp uwtable(sync)
define i32 @sums_inner_list(i32 noundef %count, ...) local_unnamed_addr #4 {
entry:
  %context = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 24, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %cmp5 = icmp sgt i32 %count, 0
  br i1 %cmp5, label %for.body, label %for.cond.cleanup

for.cond.cleanup:                                 ; preds = %for.body, %entry
  %total.0.lcssa = phi i32 [ 0, %entry ], [ %add, %for.body ]
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 24, ptr nonnull %context) #7
  ret i32 %total.0.lcssa

for.body:                                         ; preds = %entry, %for.body
  %total.07 = phi i32 [ %add, %for.body ], [ 0, %entry ]
  %i.06 = phi i32 [ %inc, %for.body ], [ 0, %entry ]
  %0 = va_arg ptr %arguments, i32
  %add = add nsw i32 %0, %total.07
  %inc = add nuw nsw i32 %i.06, 1
  %exitcond.not = icmp eq i32 %inc, %count
  br i1 %exitcond.not, label %for.cond.cleanup, label %for.body, !llvm.loop !17
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind ssp willreturn memory(none) uwtable(sync)
define i32 @reads_inner_list_before_start(i32 noundef %count, ...) local_unnamed_addr #5 {
entry:
  %context = alloca %struct.inner_list, align 8
  call void @llvm.lifetime.start.p0(i64 24, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  %0 = va_arg ptr %arguments, i32
  call void @llvm.lifetime.end.p0(i64 24, ptr nonnull %context) #7
  ret i32 %0
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind ssp willreturn uwtable(sync)
define i32 @reads_assigned_inner_list(ptr noundef %from) local_unnamed_addr #6 {
entry:
  %from.addr = alloca ptr, align 8
  %context = alloca %struct.inner_list, align 8
  store ptr %from, ptr %from.addr, align 8, !tbaa !20
  call void @llvm.lifetime.start.p0(i64 24, ptr nonnull %context) #7
  %arguments = getelementptr inbounds nuw i8, ptr %context, i64 8
  call void @llvm.va_copy.p0(ptr nonnull %arguments, ptr nonnull %from.addr)
  %0 = va_arg ptr %arguments, i32
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 24, ptr nonnull %context) #7
  ret i32 %0
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_copy.p0(ptr, ptr) #2

attributes #0 = { nofree nounwind ssp uwtable(sync) "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #1 = { mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { mustprogress nocallback nofree nosync nounwind willreturn }
attributes #3 = { nofree nounwind "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #4 = { nofree norecurse nosync nounwind ssp uwtable(sync) "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #5 = { mustprogress nofree norecurse nosync nounwind ssp willreturn memory(none) uwtable(sync) "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #6 = { mustprogress nofree norecurse nosync nounwind ssp willreturn uwtable(sync) "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #7 = { nounwind }

!llvm.module.flags = !{!0, !1, !2, !3, !4}
!llvm.ident = !{!5}

!0 = !{i32 2, !"SDK Version", [2 x i32] [i32 15, i32 5]}
!1 = !{i32 1, !"wchar_size", i32 4}
!2 = !{i32 8, !"PIC Level", i32 2}
!3 = !{i32 7, !"uwtable", i32 1}
!4 = !{i32 7, !"frame-pointer", i32 1}
!5 = !{!"Homebrew clang version 20.1.2"}
!6 = !{!7, !11, i64 8}
!7 = !{!"inner_list", !8, i64 0, !11, i64 8, !8, i64 16}
!8 = !{!"int", !9, i64 0}
!9 = !{!"omnipotent char", !10, i64 0}
!10 = !{!"Simple C/C++ TBAA"}
!11 = !{!"p1 omnipotent char", !12, i64 0}
!12 = !{!"any pointer", !9, i64 0}
!13 = !{!14, !11, i64 0}
!14 = !{!"leading_list", !11, i64 0, !8, i64 8}
!15 = !{!14, !8, i64 8}
!16 = !{!7, !8, i64 16}
!17 = distinct !{!17, !18, !19}
!18 = !{!"llvm.loop.mustprogress"}
!19 = !{!"llvm.loop.unroll.disable"}
!20 = !{!11, !11, i64 0}
