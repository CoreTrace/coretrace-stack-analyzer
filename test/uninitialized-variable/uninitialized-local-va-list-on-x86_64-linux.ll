; SPDX-License-Identifier: Apache-2.0
; The source of uninitialized-local-va-list-on-arm64-darwin.ll compiled for x86_64 Linux, where a
; va_list is an array of one structure of 24 bytes. Read by
; check_uninitialized_va_list_on_targets in run_test.py. Made with
;   clang --target=x86_64-unknown-linux-gnu -O0 -g -fno-discard-value-names \
;         -fdebug-compilation-dir=/tmp/coretrace-stack-analyzer/test/uninitialized-variable \
;         -emit-llvm -S

; ModuleID = 'uninitialized-local-va-list-on-target.c'
source_filename = "uninitialized-local-va-list-on-target.c"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

%struct.__va_list_tag = type { i32, i32, ptr, ptr }
%struct.leading_list = type { [1 x %struct.__va_list_tag], i32 }
%struct.inner_list = type { i32, [1 x %struct.__va_list_tag], i32 }

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @sums(i32 noundef %count, ...) #0 !dbg !10 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca [1 x %struct.__va_list_tag], align 16
  %total = alloca i32, align 4
  %i = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !15, !DIExpression(), !16)
    #dbg_declare(ptr %arguments, !17, !DIExpression(), !31)
  %arraydecay = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !32
  call void @llvm.va_start.p0(ptr %arraydecay), !dbg !32
    #dbg_declare(ptr %total, !33, !DIExpression(), !34)
  store i32 0, ptr %total, align 4, !dbg !34
    #dbg_declare(ptr %i, !35, !DIExpression(), !37)
  store i32 0, ptr %i, align 4, !dbg !37
  br label %for.cond, !dbg !38

for.cond:                                         ; preds = %for.inc, %entry
  %0 = load i32, ptr %i, align 4, !dbg !39
  %1 = load i32, ptr %count.addr, align 4, !dbg !41
  %cmp = icmp slt i32 %0, %1, !dbg !42
  br i1 %cmp, label %for.body, label %for.end, !dbg !43

for.body:                                         ; preds = %for.cond
  %arraydecay1 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !44
  %gp_offset_p = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay1, i32 0, i32 0, !dbg !44
  %gp_offset = load i32, ptr %gp_offset_p, align 16, !dbg !44
  %fits_in_gp = icmp ule i32 %gp_offset, 40, !dbg !44
  br i1 %fits_in_gp, label %vaarg.in_reg, label %vaarg.in_mem, !dbg !44

vaarg.in_reg:                                     ; preds = %for.body
  %2 = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay1, i32 0, i32 3, !dbg !44
  %reg_save_area = load ptr, ptr %2, align 16, !dbg !44
  %3 = getelementptr i8, ptr %reg_save_area, i32 %gp_offset, !dbg !44
  %4 = add i32 %gp_offset, 8, !dbg !44
  store i32 %4, ptr %gp_offset_p, align 16, !dbg !44
  br label %vaarg.end, !dbg !44

vaarg.in_mem:                                     ; preds = %for.body
  %overflow_arg_area_p = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay1, i32 0, i32 2, !dbg !44
  %overflow_arg_area = load ptr, ptr %overflow_arg_area_p, align 8, !dbg !44
  %overflow_arg_area.next = getelementptr i8, ptr %overflow_arg_area, i32 8, !dbg !44
  store ptr %overflow_arg_area.next, ptr %overflow_arg_area_p, align 8, !dbg !44
  br label %vaarg.end, !dbg !44

vaarg.end:                                        ; preds = %vaarg.in_mem, %vaarg.in_reg
  %vaarg.addr = phi ptr [ %3, %vaarg.in_reg ], [ %overflow_arg_area, %vaarg.in_mem ], !dbg !44
  %5 = load i32, ptr %vaarg.addr, align 4, !dbg !44
  %6 = load i32, ptr %total, align 4, !dbg !45
  %add = add nsw i32 %6, %5, !dbg !45
  store i32 %add, ptr %total, align 4, !dbg !45
  br label %for.inc, !dbg !46

for.inc:                                          ; preds = %vaarg.end
  %7 = load i32, ptr %i, align 4, !dbg !47
  %inc = add nsw i32 %7, 1, !dbg !47
  store i32 %inc, ptr %i, align 4, !dbg !47
  br label %for.cond, !dbg !48, !llvm.loop !49

for.end:                                          ; preds = %for.cond
  %arraydecay2 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !52
  call void @llvm.va_end.p0(ptr %arraydecay2), !dbg !52
  %8 = load i32, ptr %total, align 4, !dbg !53
  ret i32 %8, !dbg !54
}

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.va_start.p0(ptr) #1

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.va_end.p0(ptr) #1

; Function Attrs: noinline nounwind optnone uwtable
define dso_local void @logs(ptr noundef %format, ...) #0 !dbg !55 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 16
  %arguments = alloca [1 x %struct.__va_list_tag], align 16
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !61, !DIExpression(), !62)
    #dbg_declare(ptr %line, !63, !DIExpression(), !67)
    #dbg_declare(ptr %arguments, !68, !DIExpression(), !69)
  %arraydecay = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !70
  call void @llvm.va_start.p0(ptr %arraydecay), !dbg !70
  %arraydecay1 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !71
  %0 = load ptr, ptr %format.addr, align 8, !dbg !72
  %arraydecay2 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !73
  %call = call i32 @vsnprintf(ptr noundef %arraydecay1, i64 noundef 64, ptr noundef %0, ptr noundef %arraydecay2) #4, !dbg !74
  %arraydecay3 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !75
  call void @llvm.va_end.p0(ptr %arraydecay3), !dbg !75
  %arraydecay4 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !76
  %call5 = call i32 @puts(ptr noundef %arraydecay4), !dbg !77
  ret void, !dbg !78
}

; Function Attrs: nounwind
declare i32 @vsnprintf(ptr noundef, i64 noundef, ptr noundef, ptr noundef) #2

declare i32 @puts(ptr noundef) #3

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @sums_twice(i32 noundef %count, ...) #0 !dbg !79 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca [1 x %struct.__va_list_tag], align 16
  %again = alloca [1 x %struct.__va_list_tag], align 16
  %total = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !80, !DIExpression(), !81)
    #dbg_declare(ptr %arguments, !82, !DIExpression(), !83)
    #dbg_declare(ptr %again, !84, !DIExpression(), !85)
  %arraydecay = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !86
  call void @llvm.va_start.p0(ptr %arraydecay), !dbg !86
  %arraydecay1 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %again, i64 0, i64 0, !dbg !87
  %arraydecay2 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !87
  call void @llvm.va_copy.p0(ptr %arraydecay1, ptr %arraydecay2), !dbg !87
    #dbg_declare(ptr %total, !88, !DIExpression(), !89)
  %arraydecay3 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !90
  %gp_offset_p = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay3, i32 0, i32 0, !dbg !90
  %gp_offset = load i32, ptr %gp_offset_p, align 16, !dbg !90
  %fits_in_gp = icmp ule i32 %gp_offset, 40, !dbg !90
  br i1 %fits_in_gp, label %vaarg.in_reg, label %vaarg.in_mem, !dbg !90

vaarg.in_reg:                                     ; preds = %entry
  %0 = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay3, i32 0, i32 3, !dbg !90
  %reg_save_area = load ptr, ptr %0, align 16, !dbg !90
  %1 = getelementptr i8, ptr %reg_save_area, i32 %gp_offset, !dbg !90
  %2 = add i32 %gp_offset, 8, !dbg !90
  store i32 %2, ptr %gp_offset_p, align 16, !dbg !90
  br label %vaarg.end, !dbg !90

vaarg.in_mem:                                     ; preds = %entry
  %overflow_arg_area_p = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay3, i32 0, i32 2, !dbg !90
  %overflow_arg_area = load ptr, ptr %overflow_arg_area_p, align 8, !dbg !90
  %overflow_arg_area.next = getelementptr i8, ptr %overflow_arg_area, i32 8, !dbg !90
  store ptr %overflow_arg_area.next, ptr %overflow_arg_area_p, align 8, !dbg !90
  br label %vaarg.end, !dbg !90

vaarg.end:                                        ; preds = %vaarg.in_mem, %vaarg.in_reg
  %vaarg.addr = phi ptr [ %1, %vaarg.in_reg ], [ %overflow_arg_area, %vaarg.in_mem ], !dbg !90
  %3 = load i32, ptr %vaarg.addr, align 4, !dbg !90
  %arraydecay4 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %again, i64 0, i64 0, !dbg !91
  %gp_offset_p5 = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay4, i32 0, i32 0, !dbg !91
  %gp_offset6 = load i32, ptr %gp_offset_p5, align 16, !dbg !91
  %fits_in_gp7 = icmp ule i32 %gp_offset6, 40, !dbg !91
  br i1 %fits_in_gp7, label %vaarg.in_reg8, label %vaarg.in_mem10, !dbg !91

vaarg.in_reg8:                                    ; preds = %vaarg.end
  %4 = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay4, i32 0, i32 3, !dbg !91
  %reg_save_area9 = load ptr, ptr %4, align 16, !dbg !91
  %5 = getelementptr i8, ptr %reg_save_area9, i32 %gp_offset6, !dbg !91
  %6 = add i32 %gp_offset6, 8, !dbg !91
  store i32 %6, ptr %gp_offset_p5, align 16, !dbg !91
  br label %vaarg.end14, !dbg !91

vaarg.in_mem10:                                   ; preds = %vaarg.end
  %overflow_arg_area_p11 = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay4, i32 0, i32 2, !dbg !91
  %overflow_arg_area12 = load ptr, ptr %overflow_arg_area_p11, align 8, !dbg !91
  %overflow_arg_area.next13 = getelementptr i8, ptr %overflow_arg_area12, i32 8, !dbg !91
  store ptr %overflow_arg_area.next13, ptr %overflow_arg_area_p11, align 8, !dbg !91
  br label %vaarg.end14, !dbg !91

vaarg.end14:                                      ; preds = %vaarg.in_mem10, %vaarg.in_reg8
  %vaarg.addr15 = phi ptr [ %5, %vaarg.in_reg8 ], [ %overflow_arg_area12, %vaarg.in_mem10 ], !dbg !91
  %7 = load i32, ptr %vaarg.addr15, align 4, !dbg !91
  %add = add nsw i32 %3, %7, !dbg !92
  store i32 %add, ptr %total, align 4, !dbg !89
  %arraydecay16 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %again, i64 0, i64 0, !dbg !93
  call void @llvm.va_end.p0(ptr %arraydecay16), !dbg !93
  %arraydecay17 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !94
  call void @llvm.va_end.p0(ptr %arraydecay17), !dbg !94
  %8 = load i32, ptr %total, align 4, !dbg !95
  ret i32 %8, !dbg !96
}

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.va_copy.p0(ptr, ptr) #1

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @reads_before_start(i32 noundef %count, ...) #0 !dbg !97 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca [1 x %struct.__va_list_tag], align 16
  %first = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !98, !DIExpression(), !99)
    #dbg_declare(ptr %arguments, !100, !DIExpression(), !101)
    #dbg_declare(ptr %first, !102, !DIExpression(), !103)
  %arraydecay = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !104
  %gp_offset_p = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay, i32 0, i32 0, !dbg !104
  %gp_offset = load i32, ptr %gp_offset_p, align 16, !dbg !104
  %fits_in_gp = icmp ule i32 %gp_offset, 40, !dbg !104
  br i1 %fits_in_gp, label %vaarg.in_reg, label %vaarg.in_mem, !dbg !104

vaarg.in_reg:                                     ; preds = %entry
  %0 = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay, i32 0, i32 3, !dbg !104
  %reg_save_area = load ptr, ptr %0, align 16, !dbg !104
  %1 = getelementptr i8, ptr %reg_save_area, i32 %gp_offset, !dbg !104
  %2 = add i32 %gp_offset, 8, !dbg !104
  store i32 %2, ptr %gp_offset_p, align 16, !dbg !104
  br label %vaarg.end, !dbg !104

vaarg.in_mem:                                     ; preds = %entry
  %overflow_arg_area_p = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay, i32 0, i32 2, !dbg !104
  %overflow_arg_area = load ptr, ptr %overflow_arg_area_p, align 8, !dbg !104
  %overflow_arg_area.next = getelementptr i8, ptr %overflow_arg_area, i32 8, !dbg !104
  store ptr %overflow_arg_area.next, ptr %overflow_arg_area_p, align 8, !dbg !104
  br label %vaarg.end, !dbg !104

vaarg.end:                                        ; preds = %vaarg.in_mem, %vaarg.in_reg
  %vaarg.addr = phi ptr [ %1, %vaarg.in_reg ], [ %overflow_arg_area, %vaarg.in_mem ], !dbg !104
  %3 = load i32, ptr %vaarg.addr, align 4, !dbg !104
  store i32 %3, ptr %first, align 4, !dbg !103
  %arraydecay1 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !105
  call void @llvm.va_start.p0(ptr %arraydecay1), !dbg !105
  %arraydecay2 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !106
  call void @llvm.va_end.p0(ptr %arraydecay2), !dbg !106
  %4 = load i32, ptr %first, align 4, !dbg !107
  ret i32 %4, !dbg !108
}

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @copies_before_start(i32 noundef %count, ...) #0 !dbg !109 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca [1 x %struct.__va_list_tag], align 16
  %again = alloca [1 x %struct.__va_list_tag], align 16
  %first = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !110, !DIExpression(), !111)
    #dbg_declare(ptr %arguments, !112, !DIExpression(), !113)
    #dbg_declare(ptr %again, !114, !DIExpression(), !115)
  %arraydecay = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %again, i64 0, i64 0, !dbg !116
  %arraydecay1 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !116
  call void @llvm.va_copy.p0(ptr %arraydecay, ptr %arraydecay1), !dbg !116
  %arraydecay2 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !117
  call void @llvm.va_start.p0(ptr %arraydecay2), !dbg !117
    #dbg_declare(ptr %first, !118, !DIExpression(), !119)
  %arraydecay3 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %again, i64 0, i64 0, !dbg !120
  %gp_offset_p = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay3, i32 0, i32 0, !dbg !120
  %gp_offset = load i32, ptr %gp_offset_p, align 16, !dbg !120
  %fits_in_gp = icmp ule i32 %gp_offset, 40, !dbg !120
  br i1 %fits_in_gp, label %vaarg.in_reg, label %vaarg.in_mem, !dbg !120

vaarg.in_reg:                                     ; preds = %entry
  %0 = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay3, i32 0, i32 3, !dbg !120
  %reg_save_area = load ptr, ptr %0, align 16, !dbg !120
  %1 = getelementptr i8, ptr %reg_save_area, i32 %gp_offset, !dbg !120
  %2 = add i32 %gp_offset, 8, !dbg !120
  store i32 %2, ptr %gp_offset_p, align 16, !dbg !120
  br label %vaarg.end, !dbg !120

vaarg.in_mem:                                     ; preds = %entry
  %overflow_arg_area_p = getelementptr inbounds nuw %struct.__va_list_tag, ptr %arraydecay3, i32 0, i32 2, !dbg !120
  %overflow_arg_area = load ptr, ptr %overflow_arg_area_p, align 8, !dbg !120
  %overflow_arg_area.next = getelementptr i8, ptr %overflow_arg_area, i32 8, !dbg !120
  store ptr %overflow_arg_area.next, ptr %overflow_arg_area_p, align 8, !dbg !120
  br label %vaarg.end, !dbg !120

vaarg.end:                                        ; preds = %vaarg.in_mem, %vaarg.in_reg
  %vaarg.addr = phi ptr [ %1, %vaarg.in_reg ], [ %overflow_arg_area, %vaarg.in_mem ], !dbg !120
  %3 = load i32, ptr %vaarg.addr, align 4, !dbg !120
  store i32 %3, ptr %first, align 4, !dbg !119
  %arraydecay4 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %again, i64 0, i64 0, !dbg !121
  call void @llvm.va_end.p0(ptr %arraydecay4), !dbg !121
  %arraydecay5 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !122
  call void @llvm.va_end.p0(ptr %arraydecay5), !dbg !122
  %4 = load i32, ptr %first, align 4, !dbg !123
  ret i32 %4, !dbg !124
}

; Function Attrs: noinline nounwind optnone uwtable
define dso_local void @logs_without_start(ptr noundef %format, ...) #0 !dbg !125 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 16
  %arguments = alloca [1 x %struct.__va_list_tag], align 16
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !126, !DIExpression(), !127)
    #dbg_declare(ptr %line, !128, !DIExpression(), !129)
    #dbg_declare(ptr %arguments, !130, !DIExpression(), !131)
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !132
  %0 = load ptr, ptr %format.addr, align 8, !dbg !133
  %arraydecay1 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !134
  %call = call i32 @vsnprintf(ptr noundef %arraydecay, i64 noundef 64, ptr noundef %0, ptr noundef %arraydecay1) #4, !dbg !135
  %arraydecay2 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !136
  %call3 = call i32 @puts(ptr noundef %arraydecay2), !dbg !137
  ret void, !dbg !138
}

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @reads_past_leading_list(ptr noundef %format, ...) #0 !dbg !139 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 16
  %context = alloca %struct.leading_list, align 8
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !142, !DIExpression(), !143)
    #dbg_declare(ptr %line, !144, !DIExpression(), !145)
    #dbg_declare(ptr %context, !146, !DIExpression(), !151)
  %arguments = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 0, !dbg !152
  %arraydecay = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !153
  call void @llvm.va_start.p0(ptr %arraydecay), !dbg !153
  %arraydecay1 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !154
  %0 = load ptr, ptr %format.addr, align 8, !dbg !155
  %arguments2 = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 0, !dbg !156
  %arraydecay3 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments2, i64 0, i64 0, !dbg !157
  %call = call i32 @vsnprintf(ptr noundef %arraydecay1, i64 noundef 64, ptr noundef %0, ptr noundef %arraydecay3) #4, !dbg !158
  %arguments4 = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 0, !dbg !159
  %arraydecay5 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments4, i64 0, i64 0, !dbg !160
  call void @llvm.va_end.p0(ptr %arraydecay5), !dbg !160
  %arraydecay6 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !161
  %call7 = call i32 @puts(ptr noundef %arraydecay6), !dbg !162
  %count = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 1, !dbg !163
  %1 = load i32, ptr %count, align 8, !dbg !163
  ret i32 %1, !dbg !164
}

; Function Attrs: noinline nounwind optnone uwtable
define dso_local i32 @reads_past_inner_list(ptr noundef %format, ...) #0 !dbg !165 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 16
  %context = alloca %struct.inner_list, align 8
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !166, !DIExpression(), !167)
    #dbg_declare(ptr %line, !168, !DIExpression(), !169)
    #dbg_declare(ptr %context, !170, !DIExpression(), !176)
  %arguments = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 1, !dbg !177
  %arraydecay = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments, i64 0, i64 0, !dbg !178
  call void @llvm.va_start.p0(ptr %arraydecay), !dbg !178
  %arraydecay1 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !179
  %0 = load ptr, ptr %format.addr, align 8, !dbg !180
  %arguments2 = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 1, !dbg !181
  %arraydecay3 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments2, i64 0, i64 0, !dbg !182
  %call = call i32 @vsnprintf(ptr noundef %arraydecay1, i64 noundef 64, ptr noundef %0, ptr noundef %arraydecay3) #4, !dbg !183
  %arguments4 = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 1, !dbg !184
  %arraydecay5 = getelementptr inbounds [1 x %struct.__va_list_tag], ptr %arguments4, i64 0, i64 0, !dbg !185
  call void @llvm.va_end.p0(ptr %arraydecay5), !dbg !185
  %arraydecay6 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !186
  %call7 = call i32 @puts(ptr noundef %arraydecay6), !dbg !187
  %after = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 2, !dbg !188
  %1 = load i32, ptr %after, align 8, !dbg !188
  ret i32 %1, !dbg !189
}

attributes #0 = { noinline nounwind optnone uwtable "frame-pointer"="all" "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #1 = { nocallback nofree nosync nounwind willreturn }
attributes #2 = { nounwind "frame-pointer"="all" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #3 = { "frame-pointer"="all" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #4 = { nounwind }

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
!8 = !{i32 7, !"frame-pointer", i32 2}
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
!20 = !DICompositeType(tag: DW_TAG_array_type, baseType: !21, size: 192, elements: !29)
!21 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "__va_list_tag", size: 192, elements: !22)
!22 = !{!23, !25, !26, !28}
!23 = !DIDerivedType(tag: DW_TAG_member, name: "gp_offset", scope: !21, file: !1, line: 20, baseType: !24, size: 32)
!24 = !DIBasicType(name: "unsigned int", size: 32, encoding: DW_ATE_unsigned)
!25 = !DIDerivedType(tag: DW_TAG_member, name: "fp_offset", scope: !21, file: !1, line: 20, baseType: !24, size: 32, offset: 32)
!26 = !DIDerivedType(tag: DW_TAG_member, name: "overflow_arg_area", scope: !21, file: !1, line: 20, baseType: !27, size: 64, offset: 64)
!27 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
!28 = !DIDerivedType(tag: DW_TAG_member, name: "reg_save_area", scope: !21, file: !1, line: 20, baseType: !27, size: 64, offset: 128)
!29 = !{!30}
!30 = !DISubrange(count: 1)
!31 = !DILocation(line: 20, column: 13, scope: !10)
!32 = !DILocation(line: 21, column: 5, scope: !10)
!33 = !DILocalVariable(name: "total", scope: !10, file: !1, line: 22, type: !13)
!34 = !DILocation(line: 22, column: 9, scope: !10)
!35 = !DILocalVariable(name: "i", scope: !36, file: !1, line: 23, type: !13)
!36 = distinct !DILexicalBlock(scope: !10, file: !1, line: 23, column: 5)
!37 = !DILocation(line: 23, column: 14, scope: !36)
!38 = !DILocation(line: 23, column: 10, scope: !36)
!39 = !DILocation(line: 23, column: 21, scope: !40)
!40 = distinct !DILexicalBlock(scope: !36, file: !1, line: 23, column: 5)
!41 = !DILocation(line: 23, column: 25, scope: !40)
!42 = !DILocation(line: 23, column: 23, scope: !40)
!43 = !DILocation(line: 23, column: 5, scope: !36)
!44 = !DILocation(line: 24, column: 18, scope: !40)
!45 = !DILocation(line: 24, column: 15, scope: !40)
!46 = !DILocation(line: 24, column: 9, scope: !40)
!47 = !DILocation(line: 23, column: 32, scope: !40)
!48 = !DILocation(line: 23, column: 5, scope: !40)
!49 = distinct !{!49, !43, !50, !51}
!50 = !DILocation(line: 24, column: 49, scope: !36)
!51 = !{!"llvm.loop.mustprogress"}
!52 = !DILocation(line: 25, column: 5, scope: !10)
!53 = !DILocation(line: 26, column: 12, scope: !10)
!54 = !DILocation(line: 26, column: 5, scope: !10)
!55 = distinct !DISubprogram(name: "logs", scope: !1, file: !1, line: 29, type: !56, scopeLine: 30, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!56 = !DISubroutineType(types: !57)
!57 = !{null, !58, null}
!58 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !59, size: 64)
!59 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !60)
!60 = !DIBasicType(name: "char", size: 8, encoding: DW_ATE_signed_char)
!61 = !DILocalVariable(name: "format", arg: 1, scope: !55, file: !1, line: 29, type: !58)
!62 = !DILocation(line: 29, column: 23, scope: !55)
!63 = !DILocalVariable(name: "line", scope: !55, file: !1, line: 31, type: !64)
!64 = !DICompositeType(tag: DW_TAG_array_type, baseType: !60, size: 512, elements: !65)
!65 = !{!66}
!66 = !DISubrange(count: 64)
!67 = !DILocation(line: 31, column: 10, scope: !55)
!68 = !DILocalVariable(name: "arguments", scope: !55, file: !1, line: 32, type: !18)
!69 = !DILocation(line: 32, column: 13, scope: !55)
!70 = !DILocation(line: 33, column: 5, scope: !55)
!71 = !DILocation(line: 34, column: 15, scope: !55)
!72 = !DILocation(line: 34, column: 35, scope: !55)
!73 = !DILocation(line: 34, column: 43, scope: !55)
!74 = !DILocation(line: 34, column: 5, scope: !55)
!75 = !DILocation(line: 35, column: 5, scope: !55)
!76 = !DILocation(line: 36, column: 10, scope: !55)
!77 = !DILocation(line: 36, column: 5, scope: !55)
!78 = !DILocation(line: 37, column: 1, scope: !55)
!79 = distinct !DISubprogram(name: "sums_twice", scope: !1, file: !1, line: 39, type: !11, scopeLine: 40, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!80 = !DILocalVariable(name: "count", arg: 1, scope: !79, file: !1, line: 39, type: !13)
!81 = !DILocation(line: 39, column: 20, scope: !79)
!82 = !DILocalVariable(name: "arguments", scope: !79, file: !1, line: 41, type: !18)
!83 = !DILocation(line: 41, column: 13, scope: !79)
!84 = !DILocalVariable(name: "again", scope: !79, file: !1, line: 42, type: !18)
!85 = !DILocation(line: 42, column: 13, scope: !79)
!86 = !DILocation(line: 43, column: 5, scope: !79)
!87 = !DILocation(line: 44, column: 5, scope: !79)
!88 = !DILocalVariable(name: "total", scope: !79, file: !1, line: 45, type: !13)
!89 = !DILocation(line: 45, column: 9, scope: !79)
!90 = !DILocation(line: 45, column: 17, scope: !79)
!91 = !DILocation(line: 45, column: 52, scope: !79)
!92 = !DILocation(line: 45, column: 50, scope: !79)
!93 = !DILocation(line: 46, column: 5, scope: !79)
!94 = !DILocation(line: 47, column: 5, scope: !79)
!95 = !DILocation(line: 48, column: 12, scope: !79)
!96 = !DILocation(line: 48, column: 5, scope: !79)
!97 = distinct !DISubprogram(name: "reads_before_start", scope: !1, file: !1, line: 51, type: !11, scopeLine: 52, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!98 = !DILocalVariable(name: "count", arg: 1, scope: !97, file: !1, line: 51, type: !13)
!99 = !DILocation(line: 51, column: 28, scope: !97)
!100 = !DILocalVariable(name: "arguments", scope: !97, file: !1, line: 53, type: !18)
!101 = !DILocation(line: 53, column: 13, scope: !97)
!102 = !DILocalVariable(name: "first", scope: !97, file: !1, line: 54, type: !13)
!103 = !DILocation(line: 54, column: 9, scope: !97)
!104 = !DILocation(line: 54, column: 17, scope: !97)
!105 = !DILocation(line: 55, column: 5, scope: !97)
!106 = !DILocation(line: 56, column: 5, scope: !97)
!107 = !DILocation(line: 57, column: 12, scope: !97)
!108 = !DILocation(line: 57, column: 5, scope: !97)
!109 = distinct !DISubprogram(name: "copies_before_start", scope: !1, file: !1, line: 60, type: !11, scopeLine: 61, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!110 = !DILocalVariable(name: "count", arg: 1, scope: !109, file: !1, line: 60, type: !13)
!111 = !DILocation(line: 60, column: 29, scope: !109)
!112 = !DILocalVariable(name: "arguments", scope: !109, file: !1, line: 62, type: !18)
!113 = !DILocation(line: 62, column: 13, scope: !109)
!114 = !DILocalVariable(name: "again", scope: !109, file: !1, line: 63, type: !18)
!115 = !DILocation(line: 63, column: 13, scope: !109)
!116 = !DILocation(line: 64, column: 5, scope: !109)
!117 = !DILocation(line: 65, column: 5, scope: !109)
!118 = !DILocalVariable(name: "first", scope: !109, file: !1, line: 66, type: !13)
!119 = !DILocation(line: 66, column: 9, scope: !109)
!120 = !DILocation(line: 66, column: 17, scope: !109)
!121 = !DILocation(line: 67, column: 5, scope: !109)
!122 = !DILocation(line: 68, column: 5, scope: !109)
!123 = !DILocation(line: 69, column: 12, scope: !109)
!124 = !DILocation(line: 69, column: 5, scope: !109)
!125 = distinct !DISubprogram(name: "logs_without_start", scope: !1, file: !1, line: 72, type: !56, scopeLine: 73, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!126 = !DILocalVariable(name: "format", arg: 1, scope: !125, file: !1, line: 72, type: !58)
!127 = !DILocation(line: 72, column: 37, scope: !125)
!128 = !DILocalVariable(name: "line", scope: !125, file: !1, line: 74, type: !64)
!129 = !DILocation(line: 74, column: 10, scope: !125)
!130 = !DILocalVariable(name: "arguments", scope: !125, file: !1, line: 75, type: !18)
!131 = !DILocation(line: 75, column: 13, scope: !125)
!132 = !DILocation(line: 76, column: 15, scope: !125)
!133 = !DILocation(line: 76, column: 35, scope: !125)
!134 = !DILocation(line: 76, column: 43, scope: !125)
!135 = !DILocation(line: 76, column: 5, scope: !125)
!136 = !DILocation(line: 77, column: 10, scope: !125)
!137 = !DILocation(line: 77, column: 5, scope: !125)
!138 = !DILocation(line: 78, column: 1, scope: !125)
!139 = distinct !DISubprogram(name: "reads_past_leading_list", scope: !1, file: !1, line: 80, type: !140, scopeLine: 81, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!140 = !DISubroutineType(types: !141)
!141 = !{!13, !58, null}
!142 = !DILocalVariable(name: "format", arg: 1, scope: !139, file: !1, line: 80, type: !58)
!143 = !DILocation(line: 80, column: 41, scope: !139)
!144 = !DILocalVariable(name: "line", scope: !139, file: !1, line: 82, type: !64)
!145 = !DILocation(line: 82, column: 10, scope: !139)
!146 = !DILocalVariable(name: "context", scope: !139, file: !1, line: 83, type: !147)
!147 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "leading_list", file: !1, line: 5, size: 256, elements: !148)
!148 = !{!149, !150}
!149 = !DIDerivedType(tag: DW_TAG_member, name: "arguments", scope: !147, file: !1, line: 7, baseType: !18, size: 192)
!150 = !DIDerivedType(tag: DW_TAG_member, name: "count", scope: !147, file: !1, line: 8, baseType: !13, size: 32, offset: 192)
!151 = !DILocation(line: 83, column: 25, scope: !139)
!152 = !DILocation(line: 84, column: 32, scope: !139)
!153 = !DILocation(line: 84, column: 5, scope: !139)
!154 = !DILocation(line: 85, column: 15, scope: !139)
!155 = !DILocation(line: 85, column: 35, scope: !139)
!156 = !DILocation(line: 85, column: 51, scope: !139)
!157 = !DILocation(line: 85, column: 43, scope: !139)
!158 = !DILocation(line: 85, column: 5, scope: !139)
!159 = !DILocation(line: 86, column: 30, scope: !139)
!160 = !DILocation(line: 86, column: 5, scope: !139)
!161 = !DILocation(line: 87, column: 10, scope: !139)
!162 = !DILocation(line: 87, column: 5, scope: !139)
!163 = !DILocation(line: 88, column: 20, scope: !139)
!164 = !DILocation(line: 88, column: 5, scope: !139)
!165 = distinct !DISubprogram(name: "reads_past_inner_list", scope: !1, file: !1, line: 91, type: !140, scopeLine: 92, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !0, retainedNodes: !14)
!166 = !DILocalVariable(name: "format", arg: 1, scope: !165, file: !1, line: 91, type: !58)
!167 = !DILocation(line: 91, column: 39, scope: !165)
!168 = !DILocalVariable(name: "line", scope: !165, file: !1, line: 93, type: !64)
!169 = !DILocation(line: 93, column: 10, scope: !165)
!170 = !DILocalVariable(name: "context", scope: !165, file: !1, line: 94, type: !171)
!171 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "inner_list", file: !1, line: 11, size: 320, elements: !172)
!172 = !{!173, !174, !175}
!173 = !DIDerivedType(tag: DW_TAG_member, name: "before", scope: !171, file: !1, line: 13, baseType: !13, size: 32)
!174 = !DIDerivedType(tag: DW_TAG_member, name: "arguments", scope: !171, file: !1, line: 14, baseType: !18, size: 192, offset: 64)
!175 = !DIDerivedType(tag: DW_TAG_member, name: "after", scope: !171, file: !1, line: 15, baseType: !13, size: 32, offset: 256)
!176 = !DILocation(line: 94, column: 23, scope: !165)
!177 = !DILocation(line: 95, column: 32, scope: !165)
!178 = !DILocation(line: 95, column: 5, scope: !165)
!179 = !DILocation(line: 96, column: 15, scope: !165)
!180 = !DILocation(line: 96, column: 35, scope: !165)
!181 = !DILocation(line: 96, column: 51, scope: !165)
!182 = !DILocation(line: 96, column: 43, scope: !165)
!183 = !DILocation(line: 96, column: 5, scope: !165)
!184 = !DILocation(line: 97, column: 30, scope: !165)
!185 = !DILocation(line: 97, column: 5, scope: !165)
!186 = !DILocation(line: 98, column: 10, scope: !165)
!187 = !DILocation(line: 98, column: 5, scope: !165)
!188 = !DILocation(line: 99, column: 20, scope: !165)
!189 = !DILocation(line: 99, column: 5, scope: !165)
