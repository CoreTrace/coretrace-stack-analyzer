; SPDX-License-Identifier: Apache-2.0
; Variadic functions on z/OS, in optimized IR without debug information. clang 20 declares
; there the va_list of SystemZ, an array of one structure of 32 bytes: two longs, then two
; pointers. LLVM's va_start and va_copy (XPLINK) write one pointer at its start, and leave the
; other fields as they are. Read by check_uninitialized_va_list_on_targets in run_test.py. Made
; from the source below with
;   clang --target=s390x-ibm-zos -O1 -fno-discard-value-names -emit-llvm -S
;
; typedef __builtin_va_list va_list;
;
; long reads_first_field(int count, ...)
; {
;     va_list arguments;
;     __builtin_va_start(arguments, count);
;     long first = arguments[0].__gpr;
;     __builtin_va_end(arguments);
;     return first;
; }
;
; long reads_fpr(int count, ...)
; {
;     va_list arguments;
;     __builtin_va_start(arguments, count);
;     long fpr = arguments[0].__fpr;
;     __builtin_va_end(arguments);
;     return fpr;
; }
;
; void* reads_overflow_area(int count, ...)
; {
;     va_list arguments;
;     __builtin_va_start(arguments, count);
;     void* area = arguments[0].__overflow_arg_area;
;     __builtin_va_end(arguments);
;     return area;
; }
;
; void* reads_save_area(int count, ...)
; {
;     va_list arguments;
;     __builtin_va_start(arguments, count);
;     void* area = arguments[0].__reg_save_area;
;     __builtin_va_end(arguments);
;     return area;
; }
;
; long reads_first_field_of_copy(int count, ...)
; {
;     va_list arguments;
;     va_list again;
;     __builtin_va_start(arguments, count);
;     __builtin_va_copy(again, arguments);
;     long first = again[0].__gpr;
;     __builtin_va_end(again);
;     __builtin_va_end(arguments);
;     return first;
; }
;
; void* reads_save_area_of_copy(int count, ...)
; {
;     va_list arguments;
;     va_list again;
;     __builtin_va_start(arguments, count);
;     __builtin_va_copy(again, arguments);
;     void* area = again[0].__reg_save_area;
;     __builtin_va_end(again);
;     __builtin_va_end(arguments);
;     return area;
; }

; ModuleID = 'uninitialized-local-va-list-on-zos.c'
source_filename = "uninitialized-local-va-list-on-zos.c"
target datalayout = "E-m:l-p1:32:32-i1:8:16-i8:8:16-i64:64-f128:64-v128:64-a:8:16-n32:64"
target triple = "s390x-ibm-zos"

%struct.__va_list_tag = type { i64, i64, ptr, ptr }

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn
define i64 @reads_first_field(i32 noundef signext %count, ...) local_unnamed_addr #0 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 8
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %arguments) #3
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %0 = load i64, ptr %arguments, align 8, !tbaa !10
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %arguments) #3
  ret i64 %0
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_start.p0(ptr) #2

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_end.p0(ptr) #2

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn
define i64 @reads_fpr(i32 noundef signext %count, ...) local_unnamed_addr #0 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 8
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %arguments) #3
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %__fpr = getelementptr inbounds nuw i8, ptr %arguments, i64 8
  %0 = load i64, ptr %__fpr, align 8, !tbaa !16
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %arguments) #3
  ret i64 %0
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn
define ptr @reads_overflow_area(i32 noundef signext %count, ...) local_unnamed_addr #0 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 8
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %arguments) #3
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %__overflow_arg_area = getelementptr inbounds nuw i8, ptr %arguments, i64 16
  %0 = load ptr, ptr %__overflow_arg_area, align 8, !tbaa !17
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %arguments) #3
  ret ptr %0
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn
define ptr @reads_save_area(i32 noundef signext %count, ...) local_unnamed_addr #0 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 8
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %arguments) #3
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  %__reg_save_area = getelementptr inbounds nuw i8, ptr %arguments, i64 24
  %0 = load ptr, ptr %__reg_save_area, align 8, !tbaa !18
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %arguments) #3
  ret ptr %0
}

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn
define i64 @reads_first_field_of_copy(i32 noundef signext %count, ...) local_unnamed_addr #0 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 8
  %again = alloca [1 x %struct.__va_list_tag], align 8
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %arguments) #3
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %again) #3
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  call void @llvm.va_copy.p0(ptr nonnull %again, ptr nonnull %arguments)
  %0 = load i64, ptr %again, align 8, !tbaa !10
  call void @llvm.va_end.p0(ptr %again)
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %again) #3
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %arguments) #3
  ret i64 %0
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_copy.p0(ptr, ptr) #2

; Function Attrs: mustprogress nofree norecurse nosync nounwind willreturn
define ptr @reads_save_area_of_copy(i32 noundef signext %count, ...) local_unnamed_addr #0 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 8
  %again = alloca [1 x %struct.__va_list_tag], align 8
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %arguments) #3
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %again) #3
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  call void @llvm.va_copy.p0(ptr nonnull %again, ptr nonnull %arguments)
  %__reg_save_area = getelementptr inbounds nuw i8, ptr %again, i64 24
  %0 = load ptr, ptr %__reg_save_area, align 8, !tbaa !18
  call void @llvm.va_end.p0(ptr %again)
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %again) #3
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %arguments) #3
  ret ptr %0
}

attributes #0 = { mustprogress nofree norecurse nosync nounwind willreturn "frame-pointer"="all" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="zEC12" "target-features"="+transactional-execution" }
attributes #1 = { mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { mustprogress nocallback nofree nosync nounwind willreturn }
attributes #3 = { nounwind }

!llvm.module.flags = !{!0, !1, !2, !3, !4, !5, !6, !7, !8}
!llvm.ident = !{!9}

!0 = !{i32 1, !"wchar_size", i32 4}
!1 = !{i32 2, !"zos_product_major_version", i32 20}
!2 = !{i32 2, !"zos_product_minor_version", i32 1}
!3 = !{i32 2, !"zos_product_patchlevel", i32 2}
!4 = !{i32 1, !"zos_product_id", !"Homebrew clang"}
!5 = !{i32 1, !"zos_cu_language", !"C"}
!6 = !{i32 7, !"zos_translation_time", i32 1796761440}
!7 = !{i32 1, !"zos_le_char_mode", !"ascii"}
!8 = !{i32 7, !"frame-pointer", i32 2}
!9 = !{!"Homebrew clang version 20.1.2"}
!10 = !{!11, !12, i64 0}
!11 = !{!"__va_list_tag", !12, i64 0, !12, i64 8, !15, i64 16, !15, i64 24}
!12 = !{!"long", !13, i64 0}
!13 = !{!"omnipotent char", !14, i64 0}
!14 = !{!"Simple C/C++ TBAA"}
!15 = !{!"any pointer", !13, i64 0}
!16 = !{!11, !12, i64 8}
!17 = !{!11, !15, i64 16}
!18 = !{!11, !15, i64 24}
