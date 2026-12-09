; SPDX-License-Identifier: Apache-2.0
; Variadic functions compiled for arm64-apple-macosx, where a va_list is one pointer and va_arg
; stays an instruction. Read by check_uninitialized_va_list_on_targets in run_test.py with
; uninitialized-local-va-list-on-x86_64-linux.ll and
; uninitialized-local-va-list-on-aarch64-linux.ll, so that every machine checks the three
; forms of a va_list. Made from the source below, written without headers so that it compiles
; for every target, with
;   clang --target=arm64-apple-macosx15.0.0 -O0 -g -fno-discard-value-names \
;         -fdebug-compilation-dir=/tmp/coretrace-stack-analyzer/test/uninitialized-variable \
;         -emit-llvm -S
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
; void logs(const char* format, ...)
; {
;     char line[64];
;     va_list arguments;
;     __builtin_va_start(arguments, format);
;     vsnprintf(line, sizeof(line), format, arguments);
;     __builtin_va_end(arguments);
;     puts(line);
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
; int reads_before_start(int count, ...)
; {
;     va_list arguments;
;     int first = __builtin_va_arg(arguments, int);
;     __builtin_va_start(arguments, count);
;     __builtin_va_end(arguments);
;     return first;
; }
;
; int copies_before_start(int count, ...)
; {
;     va_list arguments;
;     va_list again;
;     __builtin_va_copy(again, arguments);
;     __builtin_va_start(arguments, count);
;     int first = __builtin_va_arg(again, int);
;     __builtin_va_end(again);
;     __builtin_va_end(arguments);
;     return first;
; }
;
; void logs_without_start(const char* format, ...)
; {
;     char line[64];
;     va_list arguments;
;     vsnprintf(line, sizeof(line), format, arguments);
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

; ModuleID = 'uninitialized-local-va-list-on-target.c'
source_filename = "uninitialized-local-va-list-on-target.c"
target datalayout = "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "arm64-apple-macosx15.0.0"

%struct.leading_list = type { ptr, i32 }
%struct.inner_list = type { i32, ptr, i32 }

; Function Attrs: noinline nounwind optnone ssp uwtable(sync)
define i32 @sums(i32 noundef %count, ...) #0 !dbg !10 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca ptr, align 8
  %total = alloca i32, align 4
  %i = alloca i32, align 4
  %varet = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !15, !DIExpression(), !16)
    #dbg_declare(ptr %arguments, !17, !DIExpression(), !22)
  call void @llvm.va_start.p0(ptr %arguments), !dbg !23
    #dbg_declare(ptr %total, !24, !DIExpression(), !25)
  store i32 0, ptr %total, align 4, !dbg !25
    #dbg_declare(ptr %i, !26, !DIExpression(), !28)
  store i32 0, ptr %i, align 4, !dbg !28
  br label %for.cond, !dbg !29

for.cond:                                         ; preds = %for.inc, %entry
  %0 = load i32, ptr %i, align 4, !dbg !30
  %1 = load i32, ptr %count.addr, align 4, !dbg !32
  %cmp = icmp slt i32 %0, %1, !dbg !33
  br i1 %cmp, label %for.body, label %for.end, !dbg !34

for.body:                                         ; preds = %for.cond
  %2 = va_arg ptr %arguments, i32, !dbg !35
  store i32 %2, ptr %varet, align 4, !dbg !35
  %3 = load i32, ptr %varet, align 4, !dbg !35
  %4 = load i32, ptr %total, align 4, !dbg !36
  %add = add nsw i32 %4, %3, !dbg !36
  store i32 %add, ptr %total, align 4, !dbg !36
  br label %for.inc, !dbg !37

for.inc:                                          ; preds = %for.body
  %5 = load i32, ptr %i, align 4, !dbg !38
  %inc = add nsw i32 %5, 1, !dbg !38
  store i32 %inc, ptr %i, align 4, !dbg !38
  br label %for.cond, !dbg !39, !llvm.loop !40

for.end:                                          ; preds = %for.cond
  call void @llvm.va_end.p0(ptr %arguments), !dbg !43
  %6 = load i32, ptr %total, align 4, !dbg !44
  ret i32 %6, !dbg !45
}

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.va_start.p0(ptr) #1

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.va_end.p0(ptr) #1

; Function Attrs: noinline nounwind optnone ssp uwtable(sync)
define void @logs(ptr noundef %format, ...) #0 !dbg !46 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 1
  %arguments = alloca ptr, align 8
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !51, !DIExpression(), !52)
    #dbg_declare(ptr %line, !53, !DIExpression(), !57)
    #dbg_declare(ptr %arguments, !58, !DIExpression(), !59)
  call void @llvm.va_start.p0(ptr %arguments), !dbg !60
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !61
  %0 = load ptr, ptr %format.addr, align 8, !dbg !62
  %1 = load ptr, ptr %arguments, align 8, !dbg !63
  %call = call i32 @vsnprintf(ptr noundef %arraydecay, i64 noundef 64, ptr noundef %0, ptr noundef %1) #4, !dbg !64
  call void @llvm.va_end.p0(ptr %arguments), !dbg !65
  %arraydecay1 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !66
  %call2 = call i32 @puts(ptr noundef %arraydecay1), !dbg !67
  ret void, !dbg !68
}

; Function Attrs: nounwind
declare i32 @vsnprintf(ptr noundef, i64 noundef, ptr noundef, ptr noundef) #2

declare i32 @puts(ptr noundef) #3

; Function Attrs: noinline nounwind optnone ssp uwtable(sync)
define i32 @sums_twice(i32 noundef %count, ...) #0 !dbg !69 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca ptr, align 8
  %again = alloca ptr, align 8
  %total = alloca i32, align 4
  %varet = alloca i32, align 4
  %varet1 = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !70, !DIExpression(), !71)
    #dbg_declare(ptr %arguments, !72, !DIExpression(), !73)
    #dbg_declare(ptr %again, !74, !DIExpression(), !75)
  call void @llvm.va_start.p0(ptr %arguments), !dbg !76
  call void @llvm.va_copy.p0(ptr %again, ptr %arguments), !dbg !77
    #dbg_declare(ptr %total, !78, !DIExpression(), !79)
  %0 = va_arg ptr %arguments, i32, !dbg !80
  store i32 %0, ptr %varet, align 4, !dbg !80
  %1 = load i32, ptr %varet, align 4, !dbg !80
  %2 = va_arg ptr %again, i32, !dbg !81
  store i32 %2, ptr %varet1, align 4, !dbg !81
  %3 = load i32, ptr %varet1, align 4, !dbg !81
  %add = add nsw i32 %1, %3, !dbg !82
  store i32 %add, ptr %total, align 4, !dbg !79
  call void @llvm.va_end.p0(ptr %again), !dbg !83
  call void @llvm.va_end.p0(ptr %arguments), !dbg !84
  %4 = load i32, ptr %total, align 4, !dbg !85
  ret i32 %4, !dbg !86
}

; Function Attrs: nocallback nofree nosync nounwind willreturn
declare void @llvm.va_copy.p0(ptr, ptr) #1

; Function Attrs: noinline nounwind optnone ssp uwtable(sync)
define i32 @reads_before_start(i32 noundef %count, ...) #0 !dbg !87 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca ptr, align 8
  %first = alloca i32, align 4
  %varet = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !88, !DIExpression(), !89)
    #dbg_declare(ptr %arguments, !90, !DIExpression(), !91)
    #dbg_declare(ptr %first, !92, !DIExpression(), !93)
  %0 = va_arg ptr %arguments, i32, !dbg !94
  store i32 %0, ptr %varet, align 4, !dbg !94
  %1 = load i32, ptr %varet, align 4, !dbg !94
  store i32 %1, ptr %first, align 4, !dbg !93
  call void @llvm.va_start.p0(ptr %arguments), !dbg !95
  call void @llvm.va_end.p0(ptr %arguments), !dbg !96
  %2 = load i32, ptr %first, align 4, !dbg !97
  ret i32 %2, !dbg !98
}

; Function Attrs: noinline nounwind optnone ssp uwtable(sync)
define i32 @copies_before_start(i32 noundef %count, ...) #0 !dbg !99 {
entry:
  %count.addr = alloca i32, align 4
  %arguments = alloca ptr, align 8
  %again = alloca ptr, align 8
  %first = alloca i32, align 4
  %varet = alloca i32, align 4
  store i32 %count, ptr %count.addr, align 4
    #dbg_declare(ptr %count.addr, !100, !DIExpression(), !101)
    #dbg_declare(ptr %arguments, !102, !DIExpression(), !103)
    #dbg_declare(ptr %again, !104, !DIExpression(), !105)
  call void @llvm.va_copy.p0(ptr %again, ptr %arguments), !dbg !106
  call void @llvm.va_start.p0(ptr %arguments), !dbg !107
    #dbg_declare(ptr %first, !108, !DIExpression(), !109)
  %0 = va_arg ptr %again, i32, !dbg !110
  store i32 %0, ptr %varet, align 4, !dbg !110
  %1 = load i32, ptr %varet, align 4, !dbg !110
  store i32 %1, ptr %first, align 4, !dbg !109
  call void @llvm.va_end.p0(ptr %again), !dbg !111
  call void @llvm.va_end.p0(ptr %arguments), !dbg !112
  %2 = load i32, ptr %first, align 4, !dbg !113
  ret i32 %2, !dbg !114
}

; Function Attrs: noinline nounwind optnone ssp uwtable(sync)
define void @logs_without_start(ptr noundef %format, ...) #0 !dbg !115 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 1
  %arguments = alloca ptr, align 8
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !116, !DIExpression(), !117)
    #dbg_declare(ptr %line, !118, !DIExpression(), !119)
    #dbg_declare(ptr %arguments, !120, !DIExpression(), !121)
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !122
  %0 = load ptr, ptr %format.addr, align 8, !dbg !123
  %1 = load ptr, ptr %arguments, align 8, !dbg !124
  %call = call i32 @vsnprintf(ptr noundef %arraydecay, i64 noundef 64, ptr noundef %0, ptr noundef %1) #4, !dbg !125
  %arraydecay1 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !126
  %call2 = call i32 @puts(ptr noundef %arraydecay1), !dbg !127
  ret void, !dbg !128
}

; Function Attrs: noinline nounwind optnone ssp uwtable(sync)
define i32 @reads_past_leading_list(ptr noundef %format, ...) #0 !dbg !129 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 1
  %context = alloca %struct.leading_list, align 8
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !132, !DIExpression(), !133)
    #dbg_declare(ptr %line, !134, !DIExpression(), !135)
    #dbg_declare(ptr %context, !136, !DIExpression(), !141)
  %arguments = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 0, !dbg !142
  call void @llvm.va_start.p0(ptr %arguments), !dbg !143
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !144
  %0 = load ptr, ptr %format.addr, align 8, !dbg !145
  %arguments1 = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 0, !dbg !146
  %1 = load ptr, ptr %arguments1, align 8, !dbg !146
  %call = call i32 @vsnprintf(ptr noundef %arraydecay, i64 noundef 64, ptr noundef %0, ptr noundef %1) #4, !dbg !147
  %arguments2 = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 0, !dbg !148
  call void @llvm.va_end.p0(ptr %arguments2), !dbg !149
  %arraydecay3 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !150
  %call4 = call i32 @puts(ptr noundef %arraydecay3), !dbg !151
  %count = getelementptr inbounds nuw %struct.leading_list, ptr %context, i32 0, i32 1, !dbg !152
  %2 = load i32, ptr %count, align 8, !dbg !152
  ret i32 %2, !dbg !153
}

; Function Attrs: noinline nounwind optnone ssp uwtable(sync)
define i32 @reads_past_inner_list(ptr noundef %format, ...) #0 !dbg !154 {
entry:
  %format.addr = alloca ptr, align 8
  %line = alloca [64 x i8], align 1
  %context = alloca %struct.inner_list, align 8
  store ptr %format, ptr %format.addr, align 8
    #dbg_declare(ptr %format.addr, !155, !DIExpression(), !156)
    #dbg_declare(ptr %line, !157, !DIExpression(), !158)
    #dbg_declare(ptr %context, !159, !DIExpression(), !165)
  %arguments = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 1, !dbg !166
  call void @llvm.va_start.p0(ptr %arguments), !dbg !167
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !168
  %0 = load ptr, ptr %format.addr, align 8, !dbg !169
  %arguments1 = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 1, !dbg !170
  %1 = load ptr, ptr %arguments1, align 8, !dbg !170
  %call = call i32 @vsnprintf(ptr noundef %arraydecay, i64 noundef 64, ptr noundef %0, ptr noundef %1) #4, !dbg !171
  %arguments2 = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 1, !dbg !172
  call void @llvm.va_end.p0(ptr %arguments2), !dbg !173
  %arraydecay3 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !174
  %call4 = call i32 @puts(ptr noundef %arraydecay3), !dbg !175
  %after = getelementptr inbounds nuw %struct.inner_list, ptr %context, i32 0, i32 2, !dbg !176
  %2 = load i32, ptr %after, align 8, !dbg !176
  ret i32 %2, !dbg !177
}

attributes #0 = { noinline nounwind optnone ssp uwtable(sync) "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #1 = { nocallback nofree nosync nounwind willreturn }
attributes #2 = { nounwind "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #3 = { "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #4 = { nounwind }

!llvm.module.flags = !{!0, !1, !2, !3, !4, !5, !6}
!llvm.dbg.cu = !{!7}
!llvm.ident = !{!9}

!0 = !{i32 2, !"SDK Version", [2 x i32] [i32 15, i32 5]}
!1 = !{i32 7, !"Dwarf Version", i32 5}
!2 = !{i32 2, !"Debug Info Version", i32 3}
!3 = !{i32 1, !"wchar_size", i32 4}
!4 = !{i32 8, !"PIC Level", i32 2}
!5 = !{i32 7, !"uwtable", i32 1}
!6 = !{i32 7, !"frame-pointer", i32 1}
!7 = distinct !DICompileUnit(language: DW_LANG_C11, file: !8, producer: "Homebrew clang version 20.1.2", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, splitDebugInlining: false, nameTableKind: Apple, sysroot: "/Library/Developer/CommandLineTools/SDKs/MacOSX15.sdk", sdk: "MacOSX15.sdk")
!8 = !DIFile(filename: "uninitialized-local-va-list-on-target.c", directory: "/tmp/coretrace-stack-analyzer/test/uninitialized-variable", checksumkind: CSK_MD5, checksum: "8c36c288145ff86f090db25148b1cafd")
!9 = !{!"Homebrew clang version 20.1.2"}
!10 = distinct !DISubprogram(name: "sums", scope: !8, file: !8, line: 18, type: !11, scopeLine: 19, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !7, retainedNodes: !14)
!11 = !DISubroutineType(types: !12)
!12 = !{!13, !13, null}
!13 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!14 = !{}
!15 = !DILocalVariable(name: "count", arg: 1, scope: !10, file: !8, line: 18, type: !13)
!16 = !DILocation(line: 18, column: 14, scope: !10)
!17 = !DILocalVariable(name: "arguments", scope: !10, file: !8, line: 20, type: !18)
!18 = !DIDerivedType(tag: DW_TAG_typedef, name: "va_list", file: !8, line: 1, baseType: !19)
!19 = !DIDerivedType(tag: DW_TAG_typedef, name: "__builtin_va_list", file: !8, baseType: !20)
!20 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !21, size: 64)
!21 = !DIBasicType(name: "char", size: 8, encoding: DW_ATE_signed_char)
!22 = !DILocation(line: 20, column: 13, scope: !10)
!23 = !DILocation(line: 21, column: 5, scope: !10)
!24 = !DILocalVariable(name: "total", scope: !10, file: !8, line: 22, type: !13)
!25 = !DILocation(line: 22, column: 9, scope: !10)
!26 = !DILocalVariable(name: "i", scope: !27, file: !8, line: 23, type: !13)
!27 = distinct !DILexicalBlock(scope: !10, file: !8, line: 23, column: 5)
!28 = !DILocation(line: 23, column: 14, scope: !27)
!29 = !DILocation(line: 23, column: 10, scope: !27)
!30 = !DILocation(line: 23, column: 21, scope: !31)
!31 = distinct !DILexicalBlock(scope: !27, file: !8, line: 23, column: 5)
!32 = !DILocation(line: 23, column: 25, scope: !31)
!33 = !DILocation(line: 23, column: 23, scope: !31)
!34 = !DILocation(line: 23, column: 5, scope: !27)
!35 = !DILocation(line: 24, column: 18, scope: !31)
!36 = !DILocation(line: 24, column: 15, scope: !31)
!37 = !DILocation(line: 24, column: 9, scope: !31)
!38 = !DILocation(line: 23, column: 32, scope: !31)
!39 = !DILocation(line: 23, column: 5, scope: !31)
!40 = distinct !{!40, !34, !41, !42}
!41 = !DILocation(line: 24, column: 49, scope: !27)
!42 = !{!"llvm.loop.mustprogress"}
!43 = !DILocation(line: 25, column: 5, scope: !10)
!44 = !DILocation(line: 26, column: 12, scope: !10)
!45 = !DILocation(line: 26, column: 5, scope: !10)
!46 = distinct !DISubprogram(name: "logs", scope: !8, file: !8, line: 29, type: !47, scopeLine: 30, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !7, retainedNodes: !14)
!47 = !DISubroutineType(types: !48)
!48 = !{null, !49, null}
!49 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !50, size: 64)
!50 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !21)
!51 = !DILocalVariable(name: "format", arg: 1, scope: !46, file: !8, line: 29, type: !49)
!52 = !DILocation(line: 29, column: 23, scope: !46)
!53 = !DILocalVariable(name: "line", scope: !46, file: !8, line: 31, type: !54)
!54 = !DICompositeType(tag: DW_TAG_array_type, baseType: !21, size: 512, elements: !55)
!55 = !{!56}
!56 = !DISubrange(count: 64)
!57 = !DILocation(line: 31, column: 10, scope: !46)
!58 = !DILocalVariable(name: "arguments", scope: !46, file: !8, line: 32, type: !18)
!59 = !DILocation(line: 32, column: 13, scope: !46)
!60 = !DILocation(line: 33, column: 5, scope: !46)
!61 = !DILocation(line: 34, column: 15, scope: !46)
!62 = !DILocation(line: 34, column: 35, scope: !46)
!63 = !DILocation(line: 34, column: 43, scope: !46)
!64 = !DILocation(line: 34, column: 5, scope: !46)
!65 = !DILocation(line: 35, column: 5, scope: !46)
!66 = !DILocation(line: 36, column: 10, scope: !46)
!67 = !DILocation(line: 36, column: 5, scope: !46)
!68 = !DILocation(line: 37, column: 1, scope: !46)
!69 = distinct !DISubprogram(name: "sums_twice", scope: !8, file: !8, line: 39, type: !11, scopeLine: 40, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !7, retainedNodes: !14)
!70 = !DILocalVariable(name: "count", arg: 1, scope: !69, file: !8, line: 39, type: !13)
!71 = !DILocation(line: 39, column: 20, scope: !69)
!72 = !DILocalVariable(name: "arguments", scope: !69, file: !8, line: 41, type: !18)
!73 = !DILocation(line: 41, column: 13, scope: !69)
!74 = !DILocalVariable(name: "again", scope: !69, file: !8, line: 42, type: !18)
!75 = !DILocation(line: 42, column: 13, scope: !69)
!76 = !DILocation(line: 43, column: 5, scope: !69)
!77 = !DILocation(line: 44, column: 5, scope: !69)
!78 = !DILocalVariable(name: "total", scope: !69, file: !8, line: 45, type: !13)
!79 = !DILocation(line: 45, column: 9, scope: !69)
!80 = !DILocation(line: 45, column: 17, scope: !69)
!81 = !DILocation(line: 45, column: 52, scope: !69)
!82 = !DILocation(line: 45, column: 50, scope: !69)
!83 = !DILocation(line: 46, column: 5, scope: !69)
!84 = !DILocation(line: 47, column: 5, scope: !69)
!85 = !DILocation(line: 48, column: 12, scope: !69)
!86 = !DILocation(line: 48, column: 5, scope: !69)
!87 = distinct !DISubprogram(name: "reads_before_start", scope: !8, file: !8, line: 51, type: !11, scopeLine: 52, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !7, retainedNodes: !14)
!88 = !DILocalVariable(name: "count", arg: 1, scope: !87, file: !8, line: 51, type: !13)
!89 = !DILocation(line: 51, column: 28, scope: !87)
!90 = !DILocalVariable(name: "arguments", scope: !87, file: !8, line: 53, type: !18)
!91 = !DILocation(line: 53, column: 13, scope: !87)
!92 = !DILocalVariable(name: "first", scope: !87, file: !8, line: 54, type: !13)
!93 = !DILocation(line: 54, column: 9, scope: !87)
!94 = !DILocation(line: 54, column: 17, scope: !87)
!95 = !DILocation(line: 55, column: 5, scope: !87)
!96 = !DILocation(line: 56, column: 5, scope: !87)
!97 = !DILocation(line: 57, column: 12, scope: !87)
!98 = !DILocation(line: 57, column: 5, scope: !87)
!99 = distinct !DISubprogram(name: "copies_before_start", scope: !8, file: !8, line: 60, type: !11, scopeLine: 61, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !7, retainedNodes: !14)
!100 = !DILocalVariable(name: "count", arg: 1, scope: !99, file: !8, line: 60, type: !13)
!101 = !DILocation(line: 60, column: 29, scope: !99)
!102 = !DILocalVariable(name: "arguments", scope: !99, file: !8, line: 62, type: !18)
!103 = !DILocation(line: 62, column: 13, scope: !99)
!104 = !DILocalVariable(name: "again", scope: !99, file: !8, line: 63, type: !18)
!105 = !DILocation(line: 63, column: 13, scope: !99)
!106 = !DILocation(line: 64, column: 5, scope: !99)
!107 = !DILocation(line: 65, column: 5, scope: !99)
!108 = !DILocalVariable(name: "first", scope: !99, file: !8, line: 66, type: !13)
!109 = !DILocation(line: 66, column: 9, scope: !99)
!110 = !DILocation(line: 66, column: 17, scope: !99)
!111 = !DILocation(line: 67, column: 5, scope: !99)
!112 = !DILocation(line: 68, column: 5, scope: !99)
!113 = !DILocation(line: 69, column: 12, scope: !99)
!114 = !DILocation(line: 69, column: 5, scope: !99)
!115 = distinct !DISubprogram(name: "logs_without_start", scope: !8, file: !8, line: 72, type: !47, scopeLine: 73, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !7, retainedNodes: !14)
!116 = !DILocalVariable(name: "format", arg: 1, scope: !115, file: !8, line: 72, type: !49)
!117 = !DILocation(line: 72, column: 37, scope: !115)
!118 = !DILocalVariable(name: "line", scope: !115, file: !8, line: 74, type: !54)
!119 = !DILocation(line: 74, column: 10, scope: !115)
!120 = !DILocalVariable(name: "arguments", scope: !115, file: !8, line: 75, type: !18)
!121 = !DILocation(line: 75, column: 13, scope: !115)
!122 = !DILocation(line: 76, column: 15, scope: !115)
!123 = !DILocation(line: 76, column: 35, scope: !115)
!124 = !DILocation(line: 76, column: 43, scope: !115)
!125 = !DILocation(line: 76, column: 5, scope: !115)
!126 = !DILocation(line: 77, column: 10, scope: !115)
!127 = !DILocation(line: 77, column: 5, scope: !115)
!128 = !DILocation(line: 78, column: 1, scope: !115)
!129 = distinct !DISubprogram(name: "reads_past_leading_list", scope: !8, file: !8, line: 80, type: !130, scopeLine: 81, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !7, retainedNodes: !14)
!130 = !DISubroutineType(types: !131)
!131 = !{!13, !49, null}
!132 = !DILocalVariable(name: "format", arg: 1, scope: !129, file: !8, line: 80, type: !49)
!133 = !DILocation(line: 80, column: 41, scope: !129)
!134 = !DILocalVariable(name: "line", scope: !129, file: !8, line: 82, type: !54)
!135 = !DILocation(line: 82, column: 10, scope: !129)
!136 = !DILocalVariable(name: "context", scope: !129, file: !8, line: 83, type: !137)
!137 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "leading_list", file: !8, line: 5, size: 128, elements: !138)
!138 = !{!139, !140}
!139 = !DIDerivedType(tag: DW_TAG_member, name: "arguments", scope: !137, file: !8, line: 7, baseType: !18, size: 64)
!140 = !DIDerivedType(tag: DW_TAG_member, name: "count", scope: !137, file: !8, line: 8, baseType: !13, size: 32, offset: 64)
!141 = !DILocation(line: 83, column: 25, scope: !129)
!142 = !DILocation(line: 84, column: 32, scope: !129)
!143 = !DILocation(line: 84, column: 5, scope: !129)
!144 = !DILocation(line: 85, column: 15, scope: !129)
!145 = !DILocation(line: 85, column: 35, scope: !129)
!146 = !DILocation(line: 85, column: 51, scope: !129)
!147 = !DILocation(line: 85, column: 5, scope: !129)
!148 = !DILocation(line: 86, column: 30, scope: !129)
!149 = !DILocation(line: 86, column: 5, scope: !129)
!150 = !DILocation(line: 87, column: 10, scope: !129)
!151 = !DILocation(line: 87, column: 5, scope: !129)
!152 = !DILocation(line: 88, column: 20, scope: !129)
!153 = !DILocation(line: 88, column: 5, scope: !129)
!154 = distinct !DISubprogram(name: "reads_past_inner_list", scope: !8, file: !8, line: 91, type: !130, scopeLine: 92, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !7, retainedNodes: !14)
!155 = !DILocalVariable(name: "format", arg: 1, scope: !154, file: !8, line: 91, type: !49)
!156 = !DILocation(line: 91, column: 39, scope: !154)
!157 = !DILocalVariable(name: "line", scope: !154, file: !8, line: 93, type: !54)
!158 = !DILocation(line: 93, column: 10, scope: !154)
!159 = !DILocalVariable(name: "context", scope: !154, file: !8, line: 94, type: !160)
!160 = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "inner_list", file: !8, line: 11, size: 192, elements: !161)
!161 = !{!162, !163, !164}
!162 = !DIDerivedType(tag: DW_TAG_member, name: "before", scope: !160, file: !8, line: 13, baseType: !13, size: 32)
!163 = !DIDerivedType(tag: DW_TAG_member, name: "arguments", scope: !160, file: !8, line: 14, baseType: !18, size: 64, offset: 64)
!164 = !DIDerivedType(tag: DW_TAG_member, name: "after", scope: !160, file: !8, line: 15, baseType: !13, size: 32, offset: 128)
!165 = !DILocation(line: 94, column: 23, scope: !154)
!166 = !DILocation(line: 95, column: 32, scope: !154)
!167 = !DILocation(line: 95, column: 5, scope: !154)
!168 = !DILocation(line: 96, column: 15, scope: !154)
!169 = !DILocation(line: 96, column: 35, scope: !154)
!170 = !DILocation(line: 96, column: 51, scope: !154)
!171 = !DILocation(line: 96, column: 5, scope: !154)
!172 = !DILocation(line: 97, column: 30, scope: !154)
!173 = !DILocation(line: 97, column: 5, scope: !154)
!174 = !DILocation(line: 98, column: 10, scope: !154)
!175 = !DILocation(line: 98, column: 5, scope: !154)
!176 = !DILocation(line: 99, column: 20, scope: !154)
!177 = !DILocation(line: 99, column: 5, scope: !154)
