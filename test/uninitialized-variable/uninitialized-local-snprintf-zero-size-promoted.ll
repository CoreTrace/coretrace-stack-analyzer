; SPDX-License-Identifier: Apache-2.0
; The sizes of uninitialized-local-snprintf-zero-size-on-path.c once mem2reg has promoted them
; to registers: no local holds the size any more. Read by
; check_uninitialized_snprintf_promoted_size in run_test.py. Made from the source below with
;   clang -O0 -g -Xclang -disable-O0-optnone -D_FORTIFY_SOURCE=0 -fno-discard-value-names \
;         -emit-llvm -S
;   opt -passes=mem2reg -S
;
; #include <stddef.h>
; #include <stdio.h>
;
; int measures_where_size_is_zero_promoted(const char* user, size_t size)
; {
;     if (size != 0)
;         return 0;
;     char line[64];
;     int length = snprintf(line, size, "user: %s", user);
;     puts(line);
;     return length;
; }
;
; int writes_where_size_is_positive_promoted(const char* user, size_t size)
; {
;     if (size == 0 || size > 64)
;         return 0;
;     char line[64];
;     int length = snprintf(line, size, "user: %s", user);
;     puts(line);
;     return length;
; }

; ModuleID = 'uninitialized-local-snprintf-zero-size-promoted.c'
source_filename = "uninitialized-local-snprintf-zero-size-promoted.c"
target datalayout = "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "arm64-apple-macosx15.5.0"

@.str = private unnamed_addr constant [9 x i8] c"user: %s\00", align 1, !dbg !0

; Function Attrs: noinline nounwind ssp uwtable(sync)
define i32 @measures_where_size_is_zero_promoted(ptr noundef %user, i64 noundef %size) #0 !dbg !17 {
entry:
  %line = alloca [64 x i8], align 1
    #dbg_value(ptr %user, !27, !DIExpression(), !28)
    #dbg_value(i64 %size, !29, !DIExpression(), !28)
  %cmp = icmp ne i64 %size, 0, !dbg !30
  br i1 %cmp, label %if.then, label %if.end, !dbg !30

if.then:                                          ; preds = %entry
  br label %return, !dbg !32

if.end:                                           ; preds = %entry
    #dbg_declare(ptr %line, !33, !DIExpression(), !37)
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !38
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef %arraydecay, i64 noundef %size, ptr noundef @.str, ptr noundef %user) #3, !dbg !39
    #dbg_value(i32 %call, !40, !DIExpression(), !28)
  %arraydecay1 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !41
  %call2 = call i32 @puts(ptr noundef %arraydecay1), !dbg !42
  br label %return, !dbg !43

return:                                           ; preds = %if.end, %if.then
  %retval.0 = phi i32 [ 0, %if.then ], [ %call, %if.end ], !dbg !28
  ret i32 %retval.0, !dbg !44
}

; Function Attrs: nounwind
declare i32 @snprintf(ptr noundef, i64 noundef, ptr noundef, ...) #1

declare i32 @puts(ptr noundef) #2

; Function Attrs: noinline nounwind ssp uwtable(sync)
define i32 @writes_where_size_is_positive_promoted(ptr noundef %user, i64 noundef %size) #0 !dbg !45 {
entry:
  %line = alloca [64 x i8], align 1
    #dbg_value(ptr %user, !46, !DIExpression(), !47)
    #dbg_value(i64 %size, !48, !DIExpression(), !47)
  %cmp = icmp eq i64 %size, 0, !dbg !49
  br i1 %cmp, label %if.then, label %lor.lhs.false, !dbg !51

lor.lhs.false:                                    ; preds = %entry
  %cmp1 = icmp ugt i64 %size, 64, !dbg !52
  br i1 %cmp1, label %if.then, label %if.end, !dbg !51

if.then:                                          ; preds = %lor.lhs.false, %entry
  br label %return, !dbg !53

if.end:                                           ; preds = %lor.lhs.false
    #dbg_declare(ptr %line, !54, !DIExpression(), !55)
  %arraydecay = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !56
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef %arraydecay, i64 noundef %size, ptr noundef @.str, ptr noundef %user) #3, !dbg !57
    #dbg_value(i32 %call, !58, !DIExpression(), !47)
  %arraydecay2 = getelementptr inbounds [64 x i8], ptr %line, i64 0, i64 0, !dbg !59
  %call3 = call i32 @puts(ptr noundef %arraydecay2), !dbg !60
  br label %return, !dbg !61

return:                                           ; preds = %if.end, %if.then
  %retval.0 = phi i32 [ 0, %if.then ], [ %call, %if.end ], !dbg !47
  ret i32 %retval.0, !dbg !62
}

attributes #0 = { noinline nounwind ssp uwtable(sync) "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #1 = { nounwind "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #2 = { "frame-pointer"="non-leaf" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="apple-m1" "target-features"="+aes,+altnzcv,+ccdp,+ccidx,+ccpp,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8a,+zcm,+zcz" }
attributes #3 = { nounwind }

!llvm.module.flags = !{!7, !8, !9, !10, !11, !12, !13}
!llvm.dbg.cu = !{!14}
!llvm.ident = !{!16}

!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(scope: null, file: !2, line: 9, type: !3, isLocal: true, isDefinition: true)
!2 = !DIFile(filename: "uninitialized-local-snprintf-zero-size-promoted.c", directory: "/tmp/coretrace-stack-analyzer/test/uninitialized-variable", checksumkind: CSK_MD5, checksum: "aa6bbd349300bd2b180a60d0f1540b57")
!3 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 72, elements: !5)
!4 = !DIBasicType(name: "char", size: 8, encoding: DW_ATE_signed_char)
!5 = !{!6}
!6 = !DISubrange(count: 9)
!7 = !{i32 2, !"SDK Version", [2 x i32] [i32 15, i32 5]}
!8 = !{i32 7, !"Dwarf Version", i32 5}
!9 = !{i32 2, !"Debug Info Version", i32 3}
!10 = !{i32 1, !"wchar_size", i32 4}
!11 = !{i32 8, !"PIC Level", i32 2}
!12 = !{i32 7, !"uwtable", i32 1}
!13 = !{i32 7, !"frame-pointer", i32 1}
!14 = distinct !DICompileUnit(language: DW_LANG_C11, file: !2, producer: "Homebrew clang version 20.1.2", isOptimized: false, runtimeVersion: 0, emissionKind: FullDebug, globals: !15, splitDebugInlining: false, nameTableKind: Apple, sysroot: "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk", sdk: "MacOSX.sdk")
!15 = !{!0}
!16 = !{!"Homebrew clang version 20.1.2"}
!17 = distinct !DISubprogram(name: "measures_where_size_is_zero_promoted", scope: !2, file: !2, line: 4, type: !18, scopeLine: 5, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !14, retainedNodes: !26)
!18 = !DISubroutineType(types: !19)
!19 = !{!20, !21, !23}
!20 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!21 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !22, size: 64)
!22 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !4)
!23 = !DIDerivedType(tag: DW_TAG_typedef, name: "size_t", file: !24, line: 18, baseType: !25)
!24 = !DIFile(filename: "/opt/homebrew/Cellar/llvm/20.1.2/lib/clang/20/include/__stddef_size_t.h", directory: "", checksumkind: CSK_MD5, checksum: "2c44e821a2b1951cde2eb0fb2e656867")
!25 = !DIBasicType(name: "unsigned long", size: 64, encoding: DW_ATE_unsigned)
!26 = !{}
!27 = !DILocalVariable(name: "user", arg: 1, scope: !17, file: !2, line: 4, type: !21)
!28 = !DILocation(line: 0, scope: !17)
!29 = !DILocalVariable(name: "size", arg: 2, scope: !17, file: !2, line: 4, type: !23)
!30 = !DILocation(line: 6, column: 14, scope: !31)
!31 = distinct !DILexicalBlock(scope: !17, file: !2, line: 6, column: 9)
!32 = !DILocation(line: 7, column: 9, scope: !31)
!33 = !DILocalVariable(name: "line", scope: !17, file: !2, line: 8, type: !34)
!34 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 512, elements: !35)
!35 = !{!36}
!36 = !DISubrange(count: 64)
!37 = !DILocation(line: 8, column: 10, scope: !17)
!38 = !DILocation(line: 9, column: 27, scope: !17)
!39 = !DILocation(line: 9, column: 18, scope: !17)
!40 = !DILocalVariable(name: "length", scope: !17, file: !2, line: 9, type: !20)
!41 = !DILocation(line: 10, column: 10, scope: !17)
!42 = !DILocation(line: 10, column: 5, scope: !17)
!43 = !DILocation(line: 11, column: 5, scope: !17)
!44 = !DILocation(line: 12, column: 1, scope: !17)
!45 = distinct !DISubprogram(name: "writes_where_size_is_positive_promoted", scope: !2, file: !2, line: 14, type: !18, scopeLine: 15, flags: DIFlagPrototyped, spFlags: DISPFlagDefinition, unit: !14, retainedNodes: !26)
!46 = !DILocalVariable(name: "user", arg: 1, scope: !45, file: !2, line: 14, type: !21)
!47 = !DILocation(line: 0, scope: !45)
!48 = !DILocalVariable(name: "size", arg: 2, scope: !45, file: !2, line: 14, type: !23)
!49 = !DILocation(line: 16, column: 14, scope: !50)
!50 = distinct !DILexicalBlock(scope: !45, file: !2, line: 16, column: 9)
!51 = !DILocation(line: 16, column: 19, scope: !50)
!52 = !DILocation(line: 16, column: 27, scope: !50)
!53 = !DILocation(line: 17, column: 9, scope: !50)
!54 = !DILocalVariable(name: "line", scope: !45, file: !2, line: 18, type: !34)
!55 = !DILocation(line: 18, column: 10, scope: !45)
!56 = !DILocation(line: 19, column: 27, scope: !45)
!57 = !DILocation(line: 19, column: 18, scope: !45)
!58 = !DILocalVariable(name: "length", scope: !45, file: !2, line: 19, type: !20)
!59 = !DILocation(line: 20, column: 10, scope: !45)
!60 = !DILocation(line: 20, column: 5, scope: !45)
!61 = !DILocation(line: 21, column: 5, scope: !45)
!62 = !DILocation(line: 22, column: 1, scope: !45)
