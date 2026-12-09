; SPDX-License-Identifier: Apache-2.0
; The use file of a pair on 32-bit PowerPC Linux, in optimized IR without debug information: a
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
; void copies_into_holder_cross_tu(struct holder* into, va_list from);
;
; int first_of_copy_through_holder_cross_tu(int count, ...)
; {
;     va_list arguments;
;     va_list again;
;     struct holder into = {&again};
;     __builtin_va_start(arguments, count);
;     copies_into_holder_cross_tu(&into, arguments);
;     int first = __builtin_va_arg(again, int);
;     __builtin_va_end(again);
;     __builtin_va_end(arguments);
;     return first;
; }
;
; unsigned short reserved_of_copy_through_holder_cross_tu(int count, ...)
; {
;     va_list arguments;
;     va_list again;
;     struct holder into = {&again};
;     __builtin_va_start(arguments, count);
;     copies_into_holder_cross_tu(&into, arguments);
;     unsigned short reserved = again[0].reserved;
;     __builtin_va_end(again);
;     __builtin_va_end(arguments);
;     return reserved;
; }

; ModuleID = 'cross-tu-uninitialized-va-list-holder-use.c'
source_filename = "cross-tu-uninitialized-va-list-holder-use.c"
target datalayout = "E-m:e-p:32:32-Fn32-i64:64-n32"
target triple = "powerpc-unknown-linux-gnu"

%struct.__va_list_tag = type { i8, i8, i16, ptr, ptr }
%struct.holder = type { ptr }

; Function Attrs: nounwind uwtable
define dso_local i32 @first_of_copy_through_holder_cross_tu(i32 noundef %count, ...) local_unnamed_addr #0 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 4
  %again = alloca [1 x %struct.__va_list_tag], align 4
  %into = alloca %struct.holder, align 4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %arguments) #4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %again) #4
  call void @llvm.lifetime.start.p0(i64 4, ptr nonnull %into) #4
  store ptr %again, ptr %into, align 4, !tbaa !5
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  call void @copies_into_holder_cross_tu(ptr noundef nonnull %into, ptr noundef nonnull %arguments) #4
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
  %8 = load i32, ptr %vaarg.addr, align 4, !tbaa !11
  call void @llvm.va_end.p0(ptr %again)
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 4, ptr nonnull %into) #4
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %again) #4
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %arguments) #4
  ret i32 %8
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_start.p0(ptr) #2

declare void @copies_into_holder_cross_tu(ptr noundef, ptr noundef) local_unnamed_addr #3

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn
declare void @llvm.va_end.p0(ptr) #2

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: nounwind uwtable
define dso_local zeroext i16 @reserved_of_copy_through_holder_cross_tu(i32 noundef %count, ...) local_unnamed_addr #0 {
entry:
  %arguments = alloca [1 x %struct.__va_list_tag], align 4
  %again = alloca [1 x %struct.__va_list_tag], align 4
  %into = alloca %struct.holder, align 4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %arguments) #4
  call void @llvm.lifetime.start.p0(i64 12, ptr nonnull %again) #4
  call void @llvm.lifetime.start.p0(i64 4, ptr nonnull %into) #4
  store ptr %again, ptr %into, align 4, !tbaa !5
  call void @llvm.va_start.p0(ptr nonnull %arguments)
  call void @copies_into_holder_cross_tu(ptr noundef nonnull %into, ptr noundef nonnull %arguments) #4
  %reserved2 = getelementptr inbounds nuw i8, ptr %again, i32 2
  %0 = load i16, ptr %reserved2, align 2, !tbaa !13
  call void @llvm.va_end.p0(ptr %again)
  call void @llvm.va_end.p0(ptr %arguments)
  call void @llvm.lifetime.end.p0(i64 4, ptr nonnull %into) #4
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %again) #4
  call void @llvm.lifetime.end.p0(i64 12, ptr nonnull %arguments) #4
  ret i16 %0
}

attributes #0 = { nounwind uwtable "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="ppc" "target-features"="-aix-shared-lib-tls-model-opt,-aix-small-local-dynamic-tls,-aix-small-local-exec-tls,-altivec,-bpermd,-crbits,-crypto,-direct-move,-extdiv,-htm,-isa-v206-instructions,-isa-v207-instructions,-isa-v30-instructions,-power8-vector,-power9-vector,-privileged,-quadword-atomics,-rop-protect,-spe,-vsx" }
attributes #1 = { mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { mustprogress nocallback nofree nosync nounwind willreturn }
attributes #3 = { "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="ppc" "target-features"="-aix-shared-lib-tls-model-opt,-aix-small-local-dynamic-tls,-aix-small-local-exec-tls,-altivec,-bpermd,-crbits,-crypto,-direct-move,-extdiv,-htm,-isa-v206-instructions,-isa-v207-instructions,-isa-v30-instructions,-power8-vector,-power9-vector,-privileged,-quadword-atomics,-rop-protect,-spe,-vsx" }
attributes #4 = { nounwind }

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
!11 = !{!12, !12, i64 0}
!12 = !{!"int", !9, i64 0}
!13 = !{!14, !15, i64 2}
!14 = !{!"__va_list_tag", !9, i64 0, !9, i64 1, !15, i64 2, !8, i64 4, !8, i64 8}
!15 = !{!"short", !9, i64 0}
