; SPDX-License-Identifier: Apache-2.0
; The source of uninitialized-local-va-list-on-arm64-darwin.ll compiled for aarch64 Linux, where a
; va_list is a structure of 32 bytes. Read by
; check_uninitialized_va_list_on_targets in run_test.py. Made with
;   clang --target=aarch64-unknown-linux-gnu -O0 -g -fno-discard-value-names \
;         -fdebug-compilation-dir=/tmp/coretrace-stack-analyzer/test/uninitialized-variable \
;         -emit-llvm -S

; ModuleID = 'uninitialized-local-va-list-on-target.c'
source_filename = "uninitialized-local-va-list-on-target.c"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "aarch64-unknown-linux-gnu"

%struct.__va_list = type { ptr, ptr, ptr, i32, i32 }
%struct.leading_list = type { %struct.__va_list, i32 }
%struct.inner_list = type { i32, %struct.__va_list, i32 }

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @sums(i32 noundef %count, ...) #0 !dbg !10 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca %struct.__va_list, align 8
  %total = alloca i32, align 4
  %i = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !15, !DIExpression(), !16)
    #dbg_declare(ptr %arguments, !17, !DIExpression(), !28)
  call void @llvm.va_start.p0(ptr %arguments), !dbg !29
    #dbg_declare(ptr %total, !30, !DIExpression(), !31)
  store i32 0, ptr %total, align 4, !dbg !31
    #dbg_declare(ptr %i, !32, !DIExpression(), !34)
  store i32 0, ptr %i, align 4, !dbg !34
  br label %for.cond, !dbg !35

for.cond:                                         ; preds = %for.inc, %entry
  %0 = load i32, ptr %i, align 4, !dbg !36
  %1 = load i32, ptr %count.addr, align 4, !dbg !38
  %cmp = icmp slt i32 %0, %1, !dbg !39
  br i1 %cmp, label %for.body, label %for.end, !dbg !40

for.body:                                         ; preds = %for.cond
  %gr_offs_p = getelementptr inbounds nuw %struct.__va_list, ptr %arguments, i32 0, i32 3, !dbg !41
  %gr_offs = load i32, ptr %gr_offs_p, align 8, !dbg !41
  %2 = icmp sge i32 %gr_offs, 0, !dbg !41
  br i1 %2, label %vaarg.on_stack, label %vaarg.maybe_reg, !dbg !41

vaarg.maybe_reg:                                  ; preds = %for.body
  %new_reg_offs = add i32 %gr_offs, 8, !dbg !41
  store i32 %new_reg_offs, ptr %gr_offs_p, align 8, !dbg !41
  %inreg = icmp sle i32 %new_reg_offs, 0, !dbg !41
  br i1 %inreg, label %vaarg.in_reg, label %vaarg.on_stack, !dbg !41

vaarg.in_reg:                                     ; preds = %vaarg.maybe_reg
  %reg_top_p = getelementptr inbounds nuw %struct.__va_list, ptr %arguments, i32 0, i32 1, !dbg !41
  %reg_top = load ptr, ptr %reg_top_p, align 8, !dbg !41
  %3 = getelementptr inbounds i8, ptr %reg_top, i32 %gr_offs, !dbg !41
  br label %vaarg.end, !dbg !41

vaarg.on_stack:                                   ; preds = %vaarg.maybe_reg, %for.body
  %stack_p = getelementptr inbounds nuw %struct.__va_list, ptr %arguments, i32 0, i32 0, !dbg !41
  %stack = load ptr, ptr %stack_p, align 8, !dbg !41
  %new_stack = getelementptr inbounds i8, ptr %stack, i64 8, !dbg !41
  store ptr %new_stack, ptr %stack_p, align 8, !dbg !41
  br label %vaarg.end, !dbg !41

vaarg.end:                                        ; preds = %vaarg.on_stack, %vaarg.in_reg
  %vaargs.addr = phi ptr [ %3, %vaarg.in_reg ], [ %stack, %vaarg.on_stack ], !dbg !41
  %4 = load i32, ptr %vaargs.addr, align 8, !dbg !41
  %5 = load i32, ptr %total, align 4, !dbg !42
  %add = add nsw i32 %5, %4, !dbg !42
  store i32 %add, ptr %total, align 4, !dbg !42
  br label %for.inc, !dbg !43

for.inc:                                          ; preds = %vaarg.end
  %6 = load i32, ptr %i, align 4, !dbg !44
  %inc = add nsw i32 %6, 1, !dbg !44
  store i32 %inc, ptr %i, align 4, !dbg !44
  br label %for.cond, !dbg !45, !llvm.loop !46

for.end:                                          ; preds = %for.cond
  call void @llvm.va_end.p0(ptr %arguments), !dbg !49
  %7 = load i32, ptr %total, align 4, !dbg !50
  ret i32 %7, !dbg !51
}

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.va_start.p0(ptr) #1

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.va_end.p0(ptr) #1

; Function Attrs: noinline nounwind optnone uwtable
define dso_local void @logs(ptr noundef %format, ...) #0 !dbg !52 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 1
  %arguments = alloca %struct.__va_list, align 8
  %byval-temp = alloca %struct.__va_list, align 8
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !58, !DIExpression(), !59)
    #dbg_declare(ptr %line, !60, !DIExpression(), !64)
    #dbg_declare(ptr %arguments, !65, !DIExpression(), !66)
  call void @llvm.va_start.p0(ptr %arguments), !dbg !67
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !68
  %0 = load ptr, ptr %format.addr, align 8, !dbg !69
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %byval-temp, ptr align 8 %arguments, i64 32, i1 false), !dbg !70
  %call = call i32 @vsnprintf(ptr noundef %arraydecay, i64 noundef 64, ptr noundef %0, ptr noundef %byval-temp) #5, !dbg !70
  call void @llvm.va_end.p0(ptr %arguments), !dbg !71
  %arraydecay1 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !72
  %call2 = call i32 @puts(ptr noundef %arraydecay1), !dbg !73
  ret void, !dbg !74
}

; Function Attrs: nounwind
declare i32 @vsnprintf(ptr noundef, i64 noundef, ptr noundef, ptr noundef) #2

; Function Attrs: nocallback nofree nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias nocapture writeonly, ptr noalias nocapture readonly, i64, i1 immarg) #3

declare i32 @puts(ptr noundef) #4

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @sums_twice(i32 noundef %count, ...) #0 !dbg !75 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca %struct.__va_list, align 8
  %again = alloca %struct.__va_list, align 8
  %total = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !76, !DIExpression(), !77)
    #dbg_declare(ptr %arguments, !78, !DIExpression(), !79)
    #dbg_declare(ptr %again, !80, !DIExpression(), !81)
  call void @llvm.va_start.p0(ptr %arguments), !dbg !82
  call void @llvm.va_copy.p0(ptr %again, ptr %arguments), !dbg !83
    #dbg_declare(ptr %total, !84, !DIExpression(), !85)
  %gr_offs_p = getelementptr inbounds nuw %struct.__va_list, ptr %arguments, i32 0, i32 3, !dbg !86
  %gr_offs = load i32, ptr %gr_offs_p, align 8, !dbg !86
  %0 = icmp sge i32 %gr_offs, 0, !dbg !86
  br i1 %0, label %vaarg.on_stack, label %vaarg.maybe_reg, !dbg !86

vaarg.maybe_reg:                                  ; preds = %entry
  %new_reg_offs = add i32 %gr_offs, 8, !dbg !86
  store i32 %new_reg_offs, ptr %gr_offs_p, align 8, !dbg !86
  %inreg = icmp sle i32 %new_reg_offs, 0, !dbg !86
  br i1 %inreg, label %vaarg.in_reg, label %vaarg.on_stack, !dbg !86

vaarg.in_reg:                                     ; preds = %vaarg.maybe_reg
  %reg_top_p = getelementptr inbounds nuw %struct.__va_list, ptr %arguments, i32 0, i32 1, !dbg !86
  %reg_top = load ptr, ptr %reg_top_p, align 8, !dbg !86
  %1 = getelementptr inbounds i8, ptr %reg_top, i32 %gr_offs, !dbg !86
  br label %vaarg.end, !dbg !86

vaarg.on_stack:                                   ; preds = %vaarg.maybe_reg, %entry
  %stack_p = getelementptr inbounds nuw %struct.__va_list, ptr %arguments, i32 0, i32 0, !dbg !86
  %stack = load ptr, ptr %stack_p, align 8, !dbg !86
  %new_stack = getelementptr inbounds i8, ptr %stack, i64 8, !dbg !86
  store ptr %new_stack, ptr %stack_p, align 8, !dbg !86
  br label %vaarg.end, !dbg !86

vaarg.end:                                        ; preds = %vaarg.on_stack, %vaarg.in_reg
  %vaargs.addr = phi ptr [ %1, %vaarg.in_reg ], [ %stack, %vaarg.on_stack ], !dbg !86
  %2 = load i32, ptr %vaargs.addr, align 8, !dbg !86
  %gr_offs_p1 = getelementptr inbounds nuw %struct.__va_list, ptr %again, i32 0, i32 3, !dbg !87
  %gr_offs2 = load i32, ptr %gr_offs_p1, align 8, !dbg !87
  %3 = icmp sge i32 %gr_offs2, 0, !dbg !87
  br i1 %3, label %vaarg.on_stack9, label %vaarg.maybe_reg3, !dbg !87

vaarg.maybe_reg3:                                 ; preds = %vaarg.end
  %new_reg_offs4 = add i32 %gr_offs2, 8, !dbg !87
  store i32 %new_reg_offs4, ptr %gr_offs_p1, align 8, !dbg !87
  %inreg5 = icmp sle i32 %new_reg_offs4, 0, !dbg !87
  br i1 %inreg5, label %vaarg.in_reg6, label %vaarg.on_stack9, !dbg !87

vaarg.in_reg6:                                    ; preds = %vaarg.maybe_reg3
  %reg_top_p7 = getelementptr inbounds nuw %struct.__va_list, ptr %again, i32 0, i32 1, !dbg !87
  %reg_top8 = load ptr, ptr %reg_top_p7, align 8, !dbg !87
  %4 = getelementptr inbounds i8, ptr %reg_top8, i32 %gr_offs2, !dbg !87
  br label %vaarg.end13, !dbg !87

vaarg.on_stack9:                                  ; preds = %vaarg.maybe_reg3, %vaarg.end
  %stack_p10 = getelementptr inbounds nuw %struct.__va_list, ptr %again, i32 0, i32 0, !dbg !87
  %stack11 = load ptr, ptr %stack_p10, align 8, !dbg !87
  %new_stack12 = getelementptr inbounds i8, ptr %stack11, i64 8, !dbg !87
  store ptr %new_stack12, ptr %stack_p10, align 8, !dbg !87
  br label %vaarg.end13, !dbg !87

vaarg.end13:                                      ; preds = %vaarg.on_stack9, %vaarg.in_reg6
  %vaargs.addr14 = phi ptr [ %4, %vaarg.in_reg6 ], [ %stack11, %vaarg.on_stack9 ], !dbg !87
  %5 = load i32, ptr %vaargs.addr14, align 8, !dbg !87
  %add = add nsw i32 %2, %5, !dbg !88
  store i32 %add, ptr %total, align 4, !dbg !85
  call void @llvm.va_end.p0(ptr %again), !dbg !89
  call void @llvm.va_end.p0(ptr %arguments), !dbg !90
  %6 = load i32, ptr %total, align 4, !dbg !91
  ret i32 %6, !dbg !92
}

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.va_copy.p0(ptr, ptr) #1

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @reads_before_start(i32 noundef %count, ...) #0 !dbg !93 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca %struct.__va_list, align 8
  %first = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !94, !DIExpression(), !95)
    #dbg_declare(ptr %arguments, !96, !DIExpression(), !97)
    #dbg_declare(ptr %first, !98, !DIExpression(), !99)
  %gr_offs_p = getelementptr inbounds nuw %struct.__va_list, ptr %arguments, i32 0, i32 3, !dbg !100
  %gr_offs = load i32, ptr %gr_offs_p, align 8, !dbg !100
  %0 = icmp sge i32 %gr_offs, 0, !dbg !100
  br i1 %0, label %vaarg.on_stack, label %vaarg.maybe_reg, !dbg !100

vaarg.maybe_reg:                                  ; preds = %entry
  %new_reg_offs = add i32 %gr_offs, 8, !dbg !100
  store i32 %new_reg_offs, ptr %gr_offs_p, align 8, !dbg !100
  %inreg = icmp sle i32 %new_reg_offs, 0, !dbg !100
  br i1 %inreg, label %vaarg.in_reg, label %vaarg.on_stack, !dbg !100

vaarg.in_reg:                                     ; preds = %vaarg.maybe_reg
  %reg_top_p = getelementptr inbounds nuw %struct.__va_list, ptr %arguments, i32 0, i32 1, !dbg !100
  %reg_top = load ptr, ptr %reg_top_p, align 8, !dbg !100
  %1 = getelementptr inbounds i8, ptr %reg_top, i32 %gr_offs, !dbg !100
  br label %vaarg.end, !dbg !100

vaarg.on_stack:                                   ; preds = %vaarg.maybe_reg, %entry
  %stack_p = getelementptr inbounds nuw %struct.__va_list, ptr %arguments, i32 0, i32 0, !dbg !100
  %stack = load ptr, ptr %stack_p, align 8, !dbg !100
  %new_stack = getelementptr inbounds i8, ptr %stack, i64 8, !dbg !100
  store ptr %new_stack, ptr %stack_p, align 8, !dbg !100
  br label %vaarg.end, !dbg !100

vaarg.end:                                        ; preds = %vaarg.on_stack, %vaarg.in_reg
  %vaargs.addr = phi ptr [ %1, %vaarg.in_reg ], [ %stack, %vaarg.on_stack ], !dbg !100
  %2 = load i32, ptr %vaargs.addr, align 8, !dbg !100
  store i32 %2, ptr %first, align 4, !dbg !99
  call void @llvm.va_start.p0(ptr %arguments), !dbg !101
  call void @llvm.va_end.p0(ptr %arguments), !dbg !102
  %3 = load i32, ptr %first, align 4, !dbg !103
  ret i32 %3, !dbg !104
}

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @copies_before_start(i32 noundef %count, ...) #0 !dbg !105 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca %struct.__va_list, align 8
  %again = alloca %struct.__va_list, align 8
  %first = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !106, !DIExpression(), !107)
    #dbg_declare(ptr %arguments, !108, !DIExpression(), !109)
    #dbg_declare(ptr %again, !110, !DIExpression(), !111)
  call void @llvm.va_copy.p0(ptr %again, ptr %arguments), !dbg !112
  call void @llvm.va_start.p0(ptr %arguments), !dbg !113
    #dbg_declare(ptr %first, !114, !DIExpression(), !115)
  %gr_offs_p = getelementptr inbounds nuw %struct.__va_list, ptr %again, i32 0, i32 3, !dbg !116
  %gr_offs = load i32, ptr %gr_offs_p, align 8, !dbg !116
  %0 = icmp sge i32 %gr_offs, 0, !dbg !116
  br i1 %0, label %vaarg.on_stack, label %vaarg.maybe_reg, !dbg !116

vaarg.maybe_reg:                                  ; preds = %entry
  %new_reg_offs = add i32 %gr_offs, 8, !dbg !116
  store i32 %new_reg_offs, ptr %gr_offs_p, align 8, !dbg !116
  %inreg = icmp sle i32 %new_reg_offs, 0, !dbg !116
  br i1 %inreg, label %vaarg.in_reg, label %vaarg.on_stack, !dbg !116

vaarg.in_reg:                                     ; preds = %vaarg.maybe_reg
  %reg_top_p = getelementptr inbounds nuw %struct.__va_list, ptr %again, i32 0, i32 1, !dbg !116
  %reg_top = load ptr, ptr %reg_top_p, align 8, !dbg !116
  %1 = getelementptr inbounds i8, ptr %reg_top, i32 %gr_offs, !dbg !116
  br label %vaarg.end, !dbg !116

vaarg.on_stack:                                   ; preds = %vaarg.maybe_reg, %entry
  %stack_p = getelementptr inbounds nuw %struct.__va_list, ptr %again, i32 0, i32 0, !dbg !116
  %stack = load ptr, ptr %stack_p, align 8, !dbg !116
  %new_stack = getelementptr inbounds i8, ptr %stack, i64 8, !dbg !116
  store ptr %new_stack, ptr %stack_p, align 8, !dbg !116
  br label %vaarg.end, !dbg !116

vaarg.end:                                        ; preds = %vaarg.on_stack, %vaarg.in_reg
  %vaargs.addr = phi ptr [ %1, %vaarg.in_reg ], [ %stack, %vaarg.on_stack ], !dbg !116
  %2 = load i32, ptr %vaargs.addr, align 8, !dbg !116
  store i32 %2, ptr %first, align 4, !dbg !115
  call void @llvm.va_end.p0(ptr %again), !dbg !117
  call void @llvm.va_end.p0(ptr %arguments), !dbg !118
  %3 = load i32, ptr %first, align 4, !dbg !119
  ret i32 %3, !dbg !120
}

; Function Attrs: noinline nounwind optnone uwtable
define dso_local void @logs_without_start(ptr noundef %format, ...) #0 !dbg !121 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 1
  %arguments = alloca %struct.__va_list, align 8
  %byval-temp = alloca %struct.__va_list, align 8
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !122, !DIExpression(), !123)
    #dbg_declare(ptr %line, !124, !DIExpression(), !125)
    #dbg_declare(ptr %arguments, !126, !DIExpression(), !127)
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !128
  %0 = load ptr, ptr %format.addr, align 8, !dbg !129
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %byval-temp, ptr align 8 %arguments, i64 32, i1 false), !dbg !130
  %call = call i32 @vsnprintf(ptr noundef %arraydecay, i64 noundef 64, ptr noundef %0, ptr noundef %byval-temp) #5, !dbg !130
  %arraydecay1 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !131
  %call2 = call i32 @puts(ptr noundef %arraydecay1), !dbg !132
  ret void, !dbg !133
}

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @reads_past_leading_list(ptr noundef %format, ...) #0 !dbg !134 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 1
  %context = alloca %struct.leading_list, align 8
  %byval-temp = alloca %struct.__va_list, align 8
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !137, !DIExpression(), !138)
    #dbg_declare(ptr %line, !139, !DIExpression(), !140)
    #dbg_declare(ptr %context, !141, !DIExpression(), !146)
  %arguments = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 0, !dbg !147
  call void @llvm.va_start.p0(ptr %arguments), !dbg !148
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !149
  %0 = load ptr, ptr %format.addr, align 8, !dbg !150
  %arguments1 = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 0, !dbg !151
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %byval-temp, ptr align 8 %arguments1, i64 32, i1 false), !dbg !152
  %call = call i32 @vsnprintf(ptr noundef %arraydecay, i64 noundef 64, ptr noundef %0, ptr noundef %byval-temp) #5, !dbg !152
  %arguments2 = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 0, !dbg !153
  call void @llvm.va_end.p0(ptr %arguments2), !dbg !154
  %arraydecay3 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !155
  %call4 = call i32 @puts(ptr noundef %arraydecay3), !dbg !156
  %count = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 1, !dbg !157
  %1 = load i32, ptr %count, align 8, !dbg !157
  ret i32 %1, !dbg !158
}

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @reads_past_inner_list(ptr noundef %format, ...) #0 !dbg !159 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 1
  %context = alloca %struct.inner_list, align 8
  %byval-temp = alloca %struct.__va_list, align 8
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !160, !DIExpression(), !161)
    #dbg_declare(ptr %line, !162, !DIExpression(), !163)
    #dbg_declare(ptr %context, !164, !DIExpression(), !170)
  %arguments = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 1, !dbg !171
  call void @llvm.va_start.p0(ptr %arguments), !dbg !172
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !173
  %0 = load ptr, ptr %format.addr, align 8, !dbg !174
  %arguments1 = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 1, !dbg !175
  call void @llvm.memcpy.p0.p0.i64(ptr align 8 %byval-temp, ptr align 8 %arguments1, i64 32, i1 false), !dbg !176
  %call = call i32 @vsnprintf(ptr noundef %arraydecay, i64 noundef 64, ptr noundef %0, ptr noundef %byval-temp) #5, !dbg !176
  %arguments2 = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 1, !dbg !177
  call void @llvm.va_end.p0(ptr %arguments2), !dbg !178
  %arraydecay3 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !179
  %call4 = call i32 @puts(ptr noundef %arraydecay3), !dbg !180
  %after = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 2, !dbg !181
  %1 = load i32, ptr %after, align 8, !dbg !181
  ret i32 %1, !dbg !182
}

attributes #0 = { noinline nounwind optnone uwtable "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="generic" "target-features"="+fp-armv8,+neon,+v8a,-fmv" }
attributes #1 = { nocallback nofree nosync nounwind willreturn }
attributes #2 = { nounwind "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="generic" "target-features"="+fp-armv8,+neon,+v8a,-fmv" }
attributes #3 = { nocallback nofree nounwind willreturn memory(argmem: readwrite) }
attributes #4 = { "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="generic" "target-features"="+fp-armv8,+neon,+v8a,-fmv" }
attributes #5 = { nounwind }

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3, !4, !5, !6, !7, !8}
!llvm.ident = !{!9}

!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, producer: "Homebrew clang version 20.1.2", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, splitDebugInlining: false, nameTableKind: None)
!1 = !DIFile(filename: "uninitialized-local-va-list-on-target.c", directory: "/tmp/coretrace-stack-analyzer/test/uninitialized-variable", checksumkind: CSK_MD5, checksum: "8c36c288145ff86f090db25148b1cafd")
!2 = !{i32 7, !"Dwarf Version", i32 5}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !{i32 1, !"wchar_size", i32 4}
!5 = !{i32 8, !"PIC Level", i32 2}
!6 = !{i32 7, !"PIE Level", i32 2}
!7 = !{i32 7, !"uwtable", i32 2}
!8 = !{i32 7, !"frame-pointer", i32 1}
!9 = !{!"Homebrew clang version 20.1.2"}
!10 = distinct !DISubprogram(name: "sums", scope: !1, file: !1, line: 18, type: !11, scopeLine: 19, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!11 = !DISubroutineType(types: !12)
!12 = !{!13, !13, null}
!13 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!14 = !{}
!15 = !DILocalVariable(name: "count", arg: 1, scope: !10, file: !1, line: 18, type: !13)
!16 = !DILocation(line: 18, column: 14, scope: !10)
!17 = !DILocalVariable(name: "arguments", scope: !10, file: !1, line: 20, type: !18)
!18 = !DIDerivedType(tag: DW_TAG_typedef, name: "va_list", file: !1, line: 1, baseType: !19)
!19 = !DIDerivedType(tag: DW_TAG_typedef, name: "__builtin_va_list", file: !1, baseType: !20)
!20 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "__va_list", size: 256, elements: !21)
!21 = !{!22, !24, !25, !26, !27}
!22 = !DIDerivedType(tag: DW_TAG_member, name: "__stack", scope: !20, file: !1, line: 20, baseType: !23, size: 64)
!23 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
!24 = !DIDerivedType(tag: DW_TAG_member, name: "__gr_top", scope: !20, file: !1, line: 20, baseType: !23, size: 64, offset: 64)
!25 = !DIDerivedType(tag: DW_TAG_member, name: "__vr_top", scope: !20, file: !1, line: 20, baseType: !23, size: 64, offset: 128)
!26 = !DIDerivedType(tag: DW_TAG_member, name: "__gr_offs", scope: !20, file: !1, line: 20, baseType: !13, size: 32, offset: 192)
!27 = !DIDerivedType(tag: DW_TAG_member, name: "__vr_offs", scope: !20, file: !1, line: 20, baseType: !13, size: 32, offset: 224)
!28 = !DILocation(line: 20, column: 13, scope: !10)
!29 = !DILocation(line: 21, column: 5, scope: !10)
!30 = !DILocalVariable(name: "total", scope: !10, file: !1, line: 22, type: !13)
!31 = !DILocation(line: 22, column: 9, scope: !10)
!32 = !DILocalVariable(name: "i", scope: !33, file: !1, line: 23, type: !13)
!33 = distinct !DILexicalBlock(scope: !10, file: !1, line: 23, column: 5)
!34 = !DILocation(line: 23, column: 14, scope: !33)
!35 = !DILocation(line: 23, column: 10, scope: !33)
!36 = !DILocation(line: 23, column: 21, scope: !37)
!37 = distinct !DILexicalBlock(scope: !33, file: !1, line: 23, column: 5)
!38 = !DILocation(line: 23, column: 25, scope: !37)
!39 = !DILocation(line: 23, column: 23, scope: !37)
!40 = !DILocation(line: 23, column: 5, scope: !33)
!41 = !DILocation(line: 24, column: 18, scope: !37)
!42 = !DILocation(line: 24, column: 15, scope: !37)
!43 = !DILocation(line: 24, column: 9, scope: !37)
!44 = !DILocation(line: 23, column: 32, scope: !37)
!45 = !DILocation(line: 23, column: 5, scope: !37)
!46 = distinct !{!46, !40, !47, !48}
!47 = !DILocation(line: 24, column: 49, scope: !33)
!48 = !{!"llvm.loop.mustprogress"}
!49 = !DILocation(line: 25, column: 5, scope: !10)
!50 = !DILocation(line: 26, column: 12, scope: !10)
!51 = !DILocation(line: 26, column: 5, scope: !10)
!52 = distinct !DISubprogram(name: "logs", scope: !1, file: !1, line: 29, type: !53, scopeLine: 30, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!53 = !DISubroutineType(types: !54)
!54 = !{null, !55, null}
!55 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !56, size: 64)
!56 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !57)
!57 = !DIBasicType(name: "char", size: 8, encoding: DW_ATE_unsigned_char)
!58 = !DILocalVariable(name: "format", arg: 1, scope: !52, file: !1, line: 29, type: !55)
!59 = !DILocation(line: 29, column: 23, scope: !52)
!60 = !DILocalVariable(name: "line", scope: !52, file: !1, line: 31, type: !61)
!61 = !DICompositeType(tag: DW_TAG_array_type, baseType: !57, size: 512, elements: !62)
!62 = !{!63}
!63 = !DISubrange(count: 64)
!64 = !DILocation(line: 31, column: 10, scope: !52)
!65 = !DILocalVariable(name: "arguments", scope: !52, file: !1, line: 32, type: !18)
!66 = !DILocation(line: 32, column: 13, scope: !52)
!67 = !DILocation(line: 33, column: 5, scope: !52)
!68 = !DILocation(line: 34, column: 15, scope: !52)
!69 = !DILocation(line: 34, column: 35, scope: !52)
!70 = !DILocation(line: 34, column: 5, scope: !52)
!71 = !DILocation(line: 35, column: 5, scope: !52)
!72 = !DILocation(line: 36, column: 10, scope: !52)
!73 = !DILocation(line: 36, column: 5, scope: !52)
!74 = !DILocation(line: 37, column: 1, scope: !52)
!75 = distinct !DISubprogram(name: "sums_twice", scope: !1, file: !1, line: 39, type: !11, scopeLine: 40, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!76 = !DILocalVariable(name: "count", arg: 1, scope: !75, file: !1, line: 39, type: !13)
!77 = !DILocation(line: 39, column: 20, scope: !75)
!78 = !DILocalVariable(name: "arguments", scope: !75, file: !1, line: 41, type: !18)
!79 = !DILocation(line: 41, column: 13, scope: !75)
!80 = !DILocalVariable(name: "again", scope: !75, file: !1, line: 42, type: !18)
!81 = !DILocation(line: 42, column: 13, scope: !75)
!82 = !DILocation(line: 43, column: 5, scope: !75)
!83 = !DILocation(line: 44, column: 5, scope: !75)
!84 = !DILocalVariable(name: "total", scope: !75, file: !1, line: 45, type: !13)
!85 = !DILocation(line: 45, column: 9, scope: !75)
!86 = !DILocation(line: 45, column: 17, scope: !75)
!87 = !DILocation(line: 45, column: 52, scope: !75)
!88 = !DILocation(line: 45, column: 50, scope: !75)
!89 = !DILocation(line: 46, column: 5, scope: !75)
!90 = !DILocation(line: 47, column: 5, scope: !75)
!91 = !DILocation(line: 48, column: 12, scope: !75)
!92 = !DILocation(line: 48, column: 5, scope: !75)
!93 = distinct !DISubprogram(name: "reads_before_start", scope: !1, file: !1, line: 51, type: !11, scopeLine: 52, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!94 = !DILocalVariable(name: "count", arg: 1, scope: !93, file: !1, line: 51, type: !13)
!95 = !DILocation(line: 51, column: 28, scope: !93)
!96 = !DILocalVariable(name: "arguments", scope: !93, file: !1, line: 53, type: !18)
!97 = !DILocation(line: 53, column: 13, scope: !93)
!98 = !DILocalVariable(name: "first", scope: !93, file: !1, line: 54, type: !13)
!99 = !DILocation(line: 54, column: 9, scope: !93)
!100 = !DILocation(line: 54, column: 17, scope: !93)
!101 = !DILocation(line: 55, column: 5, scope: !93)
!102 = !DILocation(line: 56, column: 5, scope: !93)
!103 = !DILocation(line: 57, column: 12, scope: !93)
!104 = !DILocation(line: 57, column: 5, scope: !93)
!105 = distinct !DISubprogram(name: "copies_before_start", scope: !1, file: !1, line: 60, type: !11, scopeLine: 61, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!106 = !DILocalVariable(name: "count", arg: 1, scope: !105, file: !1, line: 60, type: !13)
!107 = !DILocation(line: 60, column: 29, scope: !105)
!108 = !DILocalVariable(name: "arguments", scope: !105, file: !1, line: 62, type: !18)
!109 = !DILocation(line: 62, column: 13, scope: !105)
!110 = !DILocalVariable(name: "again", scope: !105, file: !1, line: 63, type: !18)
!111 = !DILocation(line: 63, column: 13, scope: !105)
!112 = !DILocation(line: 64, column: 5, scope: !105)
!113 = !DILocation(line: 65, column: 5, scope: !105)
!114 = !DILocalVariable(name: "first", scope: !105, file: !1, line: 66, type: !13)
!115 = !DILocation(line: 66, column: 9, scope: !105)
!116 = !DILocation(line: 66, column: 17, scope: !105)
!117 = !DILocation(line: 67, column: 5, scope: !105)
!118 = !DILocation(line: 68, column: 5, scope: !105)
!119 = !DILocation(line: 69, column: 12, scope: !105)
!120 = !DILocation(line: 69, column: 5, scope: !105)
!121 = distinct !DISubprogram(name: "logs_without_start", scope: !1, file: !1, line: 72, type: !53, scopeLine: 73, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!122 = !DILocalVariable(name: "format", arg: 1, scope: !121, file: !1, line: 72, type: !55)
!123 = !DILocation(line: 72, column: 37, scope: !121)
!124 = !DILocalVariable(name: "line", scope: !121, file: !1, line: 74, type: !61)
!125 = !DILocation(line: 74, column: 10, scope: !121)
!126 = !DILocalVariable(name: "arguments", scope: !121, file: !1, line: 75, type: !18)
!127 = !DILocation(line: 75, column: 13, scope: !121)
!128 = !DILocation(line: 76, column: 15, scope: !121)
!129 = !DILocation(line: 76, column: 35, scope: !121)
!130 = !DILocation(line: 76, column: 5, scope: !121)
!131 = !DILocation(line: 77, column: 10, scope: !121)
!132 = !DILocation(line: 77, column: 5, scope: !121)
!133 = !DILocation(line: 78, column: 1, scope: !121)
!134 = distinct !DISubprogram(name: "reads_past_leading_list", scope: !1, file: !1, line: 80, type: !135, scopeLine: 81, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!135 = !DISubroutineType(types: !136)
!136 = !{!13, !55, null}
!137 = !DILocalVariable(name: "format", arg: 1, scope: !134, file: !1, line: 80, type: !55)
!138 = !DILocation(line: 80, column: 41, scope: !134)
!139 = !DILocalVariable(name: "line", scope: !134, file: !1, line: 82, type: !61)
!140 = !DILocation(line: 82, column: 10, scope: !134)
!141 = !DILocalVariable(name: "context", scope: !134, file: !1, line: 83, type: !142)
!142 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "leading_list", file: !1, line: 5, size: 320, elements: !143)
!143 = !{!144, !145}
!144 = !DIDerivedType(tag: DW_TAG_member, name: "arguments", scope: !142, file: !1, line: 7, baseType: !18, size: 256)
!145 = !DIDerivedType(tag: DW_TAG_member, name: "count", scope: !142, file: !1, line: 8, baseType: !13, size: 32, offset: 256)
!146 = !DILocation(line: 83, column: 25, scope: !134)
!147 = !DILocation(line: 84, column: 32, scope: !134)
!148 = !DILocation(line: 84, column: 5, scope: !134)
!149 = !DILocation(line: 85, column: 15, scope: !134)
!150 = !DILocation(line: 85, column: 35, scope: !134)
!151 = !DILocation(line: 85, column: 51, scope: !134)
!152 = !DILocation(line: 85, column: 5, scope: !134)
!153 = !DILocation(line: 86, column: 30, scope: !134)
!154 = !DILocation(line: 86, column: 5, scope: !134)
!155 = !DILocation(line: 87, column: 10, scope: !134)
!156 = !DILocation(line: 87, column: 5, scope: !134)
!157 = !DILocation(line: 88, column: 20, scope: !134)
!158 = !DILocation(line: 88, column: 5, scope: !134)
!159 = distinct !DISubprogram(name: "reads_past_inner_list", scope: !1, file: !1, line: 91, type: !135, scopeLine: 92, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!160 = !DILocalVariable(name: "format", arg: 1, scope: !159, file: !1, line: 91, type: !55)
!161 = !DILocation(line: 91, column: 39, scope: !159)
!162 = !DILocalVariable(name: "line", scope: !159, file: !1, line: 93, type: !61)
!163 = !DILocation(line: 93, column: 10, scope: !159)
!164 = !DILocalVariable(name: "context", scope: !159, file: !1, line: 94, type: !165)
!165 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "inner_list", file: !1, line: 11, size: 384, elements: !166)
!166 = !{!167, !168, !169}
!167 = !DIDerivedType(tag: DW_TAG_member, name: "before", scope: !165, file: !1, line: 13, baseType: !13, size: 32)
!168 = !DIDerivedType(tag: DW_TAG_member, name: "arguments", scope: !165, file: !1, line: 14, baseType: !18, size: 256, offset: 64)
!169 = !DIDerivedType(tag: DW_TAG_member, name: "after", scope: !165, file: !1, line: 15, baseType: !13, size: 32, offset: 320)
!170 = !DILocation(line: 94, column: 23, scope: !159)
!171 = !DILocation(line: 95, column: 32, scope: !159)
!172 = !DILocation(line: 95, column: 5, scope: !159)
!173 = !DILocation(line: 96, column: 15, scope: !159)
!174 = !DILocation(line: 96, column: 35, scope: !159)
!175 = !DILocation(line: 96, column: 51, scope: !159)
!176 = !DILocation(line: 96, column: 5, scope: !159)
!177 = !DILocation(line: 97, column: 30, scope: !159)
!178 = !DILocation(line: 97, column: 5, scope: !159)
!179 = !DILocation(line: 98, column: 10, scope: !159)
!180 = !DILocation(line: 98, column: 5, scope: !159)
!181 = !DILocation(line: 99, column: 20, scope: !159)
!182 = !DILocation(line: 99, column: 5, scope: !159)
