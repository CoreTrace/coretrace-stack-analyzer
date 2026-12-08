; SPDX-License-Identifier: Apache-2.0
; Reads after a check of the result of snprintf, in optimized IR where a local of a loop body is
; used again in the next round as one piece of code, between llvm.lifetime.end and
; llvm.lifetime.start. Read by check_uninitialized_snprintf_checked_lifetime in run_test.py. Made
; from the source below with
;   clang --target=x86_64-unknown-linux-gnu -O2 -g -fno-discard-value-names \
;         -fdebug-compilation-dir=/tmp/coretrace-stack-analyzer/test/uninitialized-variable \
;         -emit-llvm -S
;
; int snprintf(char* out, unsigned long size, const char* format, ...);
; int puts(const char* text);
;
; /* The round that reads its buffer is not the one that checked what snprintf wrote there: the
;    check comes before the buffer is used again. */
; int reads_after_check_in_next_round(double value)
; {
;     int checked = 0;
;     for (int round = 0; round < 2; ++round)
;     {
;         char text[32];
;         if (checked)
;             return text[2];
;         if (snprintf(text, sizeof(text), "%f", value) < 0)
;             return 0;
;         checked = 1;
;     }
;     return 0;
; }
;
; /* The result checked is that of the round before, whose buffer is gone: the check comes after
;    the buffer is used again. */
; int reads_after_check_of_previous_round(double value)
; {
;     int length = -1;
;     for (int round = 0; round < 2; ++round)
;     {
;         char text[32];
;         if (length >= 0)
;             return text[2];
;         length = snprintf(text, sizeof(text), "%f", value);
;     }
;     return 0;
; }
;
; /* The round that checked the call reads its own buffer, then the next round reads its new one. */
; int reads_new_buffer_after_success(double value)
; {
;     int first = 0;
;     for (int round = 0; round < 2; ++round)
;     {
;         char text[32];
;         if (round == 1)
;             return first + text[2];
;         if (snprintf(text, sizeof(text), "%f", value) < 0)
;             return 0;
;         first = text[1];
;     }
;     return 0;
; }
;
; /* The buffer keeps one lifetime from the call to the read. */
; int reads_in_same_lifetime(double value)
; {
;     char text[32];
;     if (snprintf(text, sizeof(text), "%f", value) < 0)
;     {
;         puts("failed");
;         return 0;
;     }
;     return text[2];
; }
;
; /* Each round checks the call that wrote its own buffer, and reads it. */
; int reads_in_each_round(double value)
; {
;     int total = 0;
;     for (int round = 0; round < 2; ++round)
;     {
;         char text[32];
;         if (snprintf(text, sizeof(text), "%f", value) < 0)
;         {
;             puts("failed");
;             return 0;
;         }
;         total += text[2];
;     }
;     return total;
; }

; ModuleID = 'uninitialized-local-snprintf-checked-lifetime.c'
source_filename = "uninitialized-local-snprintf-checked-lifetime.c"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

@.str = private unnamed_addr constant [3 x i8] c"%f\00", align 1, !dbg !0
@.str.1 = private unnamed_addr constant [7 x i8] c"failed\00", align 1, !dbg !7

; Function Attrs: nofree nounwind uwtable
define dso_local range(i32 -128, 128) i32 @reads_after_check_in_next_round(double noundef %value) local_unnamed_addr #0 !dbg !22 {
entry:
  %text = alloca [32 x i8], align 16, !DIAssignID !38
    #dbg_assign(i1 undef, !32, !DIExpression(), !38, ptr %text, !DIExpression(), !39)
    #dbg_value(double %value, !28, !DIExpression(), !40)
    #dbg_value(i32 0, !30, !DIExpression(), !41)
    #dbg_value(i1 poison, !29, !DIExpression(DW_OP_LLVM_convert, 1, DW_ATE_signed, DW_OP_LLVM_convert, 32, DW_ATE_signed, DW_OP_stack_value), !40)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !42
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef nonnull dereferenceable(1) %text, i64 noundef 32, ptr noundef nonnull @.str, double noundef %value) #3, !dbg !43
  %cmp1 = icmp slt i32 %call, 0, !dbg !45
    #dbg_value(i32 poison, !29, !DIExpression(), !40)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !46
    #dbg_value(i32 0, !30, !DIExpression(DW_OP_plus_uconst, 1, DW_OP_stack_value), !41)
  br i1 %cmp1, label %cleanup5, label %cleanup.thread

cleanup.thread:                                   ; preds = %entry
    #dbg_value(i32 1, !30, !DIExpression(), !41)
    #dbg_value(i1 poison, !29, !DIExpression(DW_OP_LLVM_convert, 1, DW_ATE_signed, DW_OP_LLVM_convert, 32, DW_ATE_signed, DW_OP_stack_value), !40)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !42
  %arrayidx = getelementptr inbounds nuw i8, ptr %text, i64 2, !dbg !47
  %0 = load i8, ptr %arrayidx, align 2, !dbg !47, !tbaa !49
  %conv = sext i8 %0 to i32, !dbg !47
    #dbg_value(i32 poison, !29, !DIExpression(), !40)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !46
  br label %cleanup5

cleanup5:                                         ; preds = %entry, %cleanup.thread
  %spec.select = phi i32 [ %conv, %cleanup.thread ], [ 0, %entry ]
  ret i32 %spec.select, !dbg !52
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: nofree nounwind
declare !dbg !53 noundef i32 @snprintf(ptr noalias nocapture noundef writeonly, i64 noundef, ptr nocapture noundef readonly, ...) local_unnamed_addr #2

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: nofree nounwind uwtable
define dso_local range(i32 -128, 128) i32 @reads_after_check_of_previous_round(double noundef %value) local_unnamed_addr #0 !dbg !60 {
for.inc:
  %text = alloca [32 x i8], align 16, !DIAssignID !69
    #dbg_assign(i1 undef, !66, !DIExpression(), !69, ptr %text, !DIExpression(), !70)
    #dbg_value(double %value, !62, !DIExpression(), !71)
    #dbg_value(i32 0, !64, !DIExpression(), !72)
    #dbg_value(i32 -1, !63, !DIExpression(), !71)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !73
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef nonnull dereferenceable(1) %text, i64 noundef 32, ptr noundef nonnull @.str, double noundef %value) #3, !dbg !74
    #dbg_value(i32 %call, !63, !DIExpression(), !71)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !75
    #dbg_value(i32 1, !64, !DIExpression(), !72)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !73
  %cmp1.1 = icmp slt i32 %call, 0, !dbg !76
  br i1 %cmp1.1, label %for.inc.1, label %cleanup, !dbg !76

cleanup:                                          ; preds = %for.inc
  %arrayidx.phi.trans.insert = getelementptr inbounds nuw i8, ptr %text, i64 2
  %.pre = load i8, ptr %arrayidx.phi.trans.insert, align 2, !dbg !78, !tbaa !49
  %conv = sext i8 %.pre to i32, !dbg !78
    #dbg_value(i32 poison, !63, !DIExpression(), !71)
  br label %cleanup2

for.inc.1:                                        ; preds = %for.inc
  %call.1 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef nonnull dereferenceable(1) %text, i64 noundef 32, ptr noundef nonnull @.str, double noundef %value) #3, !dbg !74
    #dbg_value(i32 %call.1, !63, !DIExpression(), !71)
    #dbg_value(i32 2, !64, !DIExpression(), !72)
  br label %cleanup2, !dbg !79

cleanup2:                                         ; preds = %for.inc.1, %cleanup
  %spec.select = phi i32 [ %conv, %cleanup ], [ 0, %for.inc.1 ]
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !75
  ret i32 %spec.select, !dbg !79
}

; Function Attrs: nofree nounwind uwtable
define dso_local range(i32 -256, 255) i32 @reads_new_buffer_after_success(double noundef %value) local_unnamed_addr #0 !dbg !80 {
entry:
  %text = alloca [32 x i8], align 16, !DIAssignID !89
    #dbg_assign(i1 undef, !86, !DIExpression(), !89, ptr %text, !DIExpression(), !90)
    #dbg_value(double %value, !82, !DIExpression(), !91)
    #dbg_value(i32 0, !84, !DIExpression(), !92)
    #dbg_value(i32 0, !83, !DIExpression(), !91)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !93
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef nonnull dereferenceable(1) %text, i64 noundef 32, ptr noundef nonnull @.str, double noundef %value) #3, !dbg !94
  %cmp2 = icmp slt i32 %call, 0, !dbg !96
  br i1 %cmp2, label %cleanup8, label %if.then, !dbg !96

if.then:                                          ; preds = %entry
  %arrayidx6 = getelementptr inbounds nuw i8, ptr %text, i64 1
  %0 = load i8, ptr %arrayidx6, align 1, !dbg !97, !tbaa !49
  %conv7 = sext i8 %0 to i32, !dbg !97
    #dbg_value(i32 %conv7, !83, !DIExpression(), !91)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !98
    #dbg_value(i32 1, !84, !DIExpression(), !92)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !93
  %arrayidx = getelementptr inbounds nuw i8, ptr %text, i64 2, !dbg !99
  %1 = load i8, ptr %arrayidx, align 2, !dbg !99, !tbaa !49
  %conv = sext i8 %1 to i32, !dbg !99
  %add = add nsw i32 %conv7, %conv, !dbg !101
  br label %cleanup8, !dbg !102

cleanup8:                                         ; preds = %if.then, %entry
  %retval.1.ph = phi i32 [ %add, %if.then ], [ 0, %entry ]
    #dbg_value(i32 poison, !83, !DIExpression(), !91)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !98
  ret i32 %retval.1.ph, !dbg !103
}

; Function Attrs: nofree nounwind uwtable
define dso_local range(i32 -128, 128) i32 @reads_in_same_lifetime(double noundef %value) local_unnamed_addr #0 !dbg !104 {
entry:
  %text = alloca [32 x i8], align 16, !DIAssignID !108
    #dbg_assign(i1 undef, !107, !DIExpression(), !108, ptr %text, !DIExpression(), !109)
    #dbg_value(double %value, !106, !DIExpression(), !109)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !110
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef nonnull dereferenceable(1) %text, i64 noundef 32, ptr noundef nonnull @.str, double noundef %value) #3, !dbg !111
  %cmp = icmp slt i32 %call, 0, !dbg !113
  br i1 %cmp, label %if.then, label %if.end, !dbg !113

if.then:                                          ; preds = %entry
  %call1 = tail call i32 @puts(ptr noundef nonnull dereferenceable(1) @.str.1), !dbg !114
  br label %cleanup, !dbg !116

if.end:                                           ; preds = %entry
  %arrayidx = getelementptr inbounds nuw i8, ptr %text, i64 2, !dbg !117
  %0 = load i8, ptr %arrayidx, align 2, !dbg !117, !tbaa !49
  %conv = sext i8 %0 to i32, !dbg !117
  br label %cleanup, !dbg !118

cleanup:                                          ; preds = %if.end, %if.then
  %retval.0 = phi i32 [ 0, %if.then ], [ %conv, %if.end ], !dbg !109
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !119
  ret i32 %retval.0, !dbg !119
}

; Function Attrs: nofree nounwind
declare !dbg !120 noundef i32 @puts(ptr nocapture noundef readonly) local_unnamed_addr #2

; Function Attrs: nofree nounwind uwtable
define dso_local range(i32 -256, 255) i32 @reads_in_each_round(double noundef %value) local_unnamed_addr #0 !dbg !123 {
entry:
  %text = alloca [32 x i8], align 16, !DIAssignID !132
    #dbg_assign(i1 undef, !129, !DIExpression(), !132, ptr %text, !DIExpression(), !133)
    #dbg_value(double %value, !125, !DIExpression(), !134)
    #dbg_value(i32 0, !126, !DIExpression(), !134)
    #dbg_value(i32 0, !127, !DIExpression(), !135)
  %arrayidx = getelementptr inbounds nuw i8, ptr %text, i64 2
    #dbg_value(i32 0, !127, !DIExpression(), !135)
    #dbg_value(i32 0, !126, !DIExpression(), !134)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !136
  %call = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef nonnull dereferenceable(1) %text, i64 noundef 32, ptr noundef nonnull @.str, double noundef %value) #3, !dbg !137
  %cmp1 = icmp sgt i32 %call, -1, !dbg !139
  br i1 %cmp1, label %for.inc, label %cleanup, !dbg !139

cleanup:                                          ; preds = %for.inc, %entry
  %call2 = tail call i32 @puts(ptr noundef nonnull dereferenceable(1) @.str.1), !dbg !140
    #dbg_value(i32 undef, !126, !DIExpression(), !134)
  br label %cleanup3

for.inc:                                          ; preds = %entry
  %0 = load i8, ptr %arrayidx, align 2, !dbg !142, !tbaa !49
    #dbg_value(i8 %0, !126, !DIExpression(DW_OP_LLVM_convert, 8, DW_ATE_signed, DW_OP_LLVM_convert, 32, DW_ATE_signed, DW_OP_stack_value), !134)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !143
    #dbg_value(i32 1, !127, !DIExpression(), !135)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !136
  %call.1 = call i32 (ptr, i64, ptr, ...) @snprintf(ptr noundef nonnull dereferenceable(1) %text, i64 noundef 32, ptr noundef nonnull @.str, double noundef %value) #3, !dbg !137
  %cmp1.1 = icmp sgt i32 %call.1, -1, !dbg !139
  br i1 %cmp1.1, label %for.inc.1, label %cleanup, !dbg !139

for.inc.1:                                        ; preds = %for.inc
  %conv = sext i8 %0 to i32, !dbg !142
    #dbg_value(i32 %conv, !126, !DIExpression(), !134)
  %1 = load i8, ptr %arrayidx, align 2, !dbg !142, !tbaa !49
  %conv.1 = sext i8 %1 to i32, !dbg !142
  %add.1 = add nsw i32 %conv, %conv.1, !dbg !144
    #dbg_value(i32 %add.1, !126, !DIExpression(), !134)
    #dbg_value(i32 2, !127, !DIExpression(), !135)
  br label %cleanup3, !dbg !145

cleanup3:                                         ; preds = %for.inc.1, %cleanup
  %spec.select = phi i32 [ 0, %cleanup ], [ %add.1, %for.inc.1 ]
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !143
    #dbg_value(i32 poison, !126, !DIExpression(), !134)
  ret i32 %spec.select, !dbg !145
}

attributes #0 = { nofree nounwind uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #1 = { mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { nofree nounwind "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #3 = { nounwind }

!llvm.dbg.cu = !{!12}
!llvm.module.flags = !{!14, !15, !16, !17, !18, !19, !20}
!llvm.ident = !{!21}

!0 = !DIGlobalVariableExpression(var: !1, expr: !DIExpression())
!1 = distinct !DIGlobalVariable(scope: null, file: !2, line: 14, type: !3, isLocal: true, isDefinition: true)
!2 = !DIFile(filename: "uninitialized-local-snprintf-checked-lifetime.c", directory: "/tmp/coretrace-stack-analyzer/test/uninitialized-variable", checksumkind: CSK_MD5, checksum: "aa6ba828138625205facaf5a6bd83a38")
!3 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 24, elements: !5)
!4 = !DIBasicType(name: "char", size: 8, encoding: DW_ATE_signed_char)
!5 = !{!6}
!6 = !DISubrange(count: 3)
!7 = !DIGlobalVariableExpression(var: !8, expr: !DIExpression())
!8 = distinct !DIGlobalVariable(scope: null, file: !2, line: 58, type: !9, isLocal: true, isDefinition: true)
!9 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 56, elements: !10)
!10 = !{!11}
!11 = !DISubrange(count: 7)
!12 = distinct !DICompileUnit(language: DW_LANG_C11, file: !2, producer: "Homebrew clang version 20.1.2", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, globals: !13, splitDebugInlining: false, nameTableKind: None)
!13 = !{!0, !7}
!14 = !{i32 7, !"Dwarf Version", i32 5}
!15 = !{i32 2, !"Debug Info Version", i32 3}
!16 = !{i32 1, !"wchar_size", i32 4}
!17 = !{i32 8, !"PIC Level", i32 2}
!18 = !{i32 7, !"PIE Level", i32 2}
!19 = !{i32 7, !"uwtable", i32 2}
!20 = !{i32 7, !"debug-info-assignment-tracking", i1 true}
!21 = !{!"Homebrew clang version 20.1.2"}
!22 = distinct !DISubprogram(name: "reads_after_check_in_next_round", scope: !2, file: !2, line: 6, type: !23, scopeLine: 7, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !12, retainedNodes: !27)
!23 = !DISubroutineType(types: !24)
!24 = !{!25, !26}
!25 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!26 = !DIBasicType(name: "double", size: 64, encoding: DW_ATE_float)
!27 = !{!28, !29, !30, !32}
!28 = !DILocalVariable(name: "value", arg: 1, scope: !22, file: !2, line: 6, type: !26)
!29 = !DILocalVariable(name: "checked", scope: !22, file: !2, line: 8, type: !25)
!30 = !DILocalVariable(name: "round", scope: !31, file: !2, line: 9, type: !25)
!31 = distinct !DILexicalBlock(scope: !22, file: !2, line: 9, column: 5)
!32 = !DILocalVariable(name: "text", scope: !33, file: !2, line: 11, type: !35)
!33 = distinct !DILexicalBlock(scope: !34, file: !2, line: 10, column: 5)
!34 = distinct !DILexicalBlock(scope: !31, file: !2, line: 9, column: 5)
!35 = !DICompositeType(tag: DW_TAG_array_type, baseType: !4, size: 256, elements: !36)
!36 = !{!37}
!37 = !DISubrange(count: 32)
!38 = distinct !DIAssignID()
!39 = !DILocation(line: 0, scope: !33)
!40 = !DILocation(line: 0, scope: !22)
!41 = !DILocation(line: 0, scope: !31)
!42 = !DILocation(line: 11, column: 9, scope: !33)
!43 = !DILocation(line: 14, column: 13, scope: !44)
!44 = distinct !DILexicalBlock(scope: !33, file: !2, line: 14, column: 13)
!45 = !DILocation(line: 14, column: 55, scope: !44)
!46 = !DILocation(line: 17, column: 5, scope: !34)
!47 = !DILocation(line: 13, column: 20, scope: !48)
!48 = distinct !DILexicalBlock(scope: !33, file: !2, line: 12, column: 13)
!49 = !{!50, !50, i64 0}
!50 = !{!"omnipotent char", !51, i64 0}
!51 = !{!"Simple C/C++ TBAA"}
!52 = !DILocation(line: 19, column: 1, scope: !22)
!53 = !DISubprogram(name: "snprintf", scope: !2, file: !2, line: 1, type: !54, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!54 = !DISubroutineType(types: !55)
!55 = !{!25, !56, !57, !58, null}
!56 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !4, size: 64)
!57 = !DIBasicType(name: "unsigned long", size: 64, encoding: DW_ATE_unsigned)
!58 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !59, size: 64)
!59 = !DIDerivedType(tag: DW_TAG_const_type, baseType: !4)
!60 = distinct !DISubprogram(name: "reads_after_check_of_previous_round", scope: !2, file: !2, line: 23, type: !23, scopeLine: 24, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !12, retainedNodes: !61)
!61 = !{!62, !63, !64, !66}
!62 = !DILocalVariable(name: "value", arg: 1, scope: !60, file: !2, line: 23, type: !26)
!63 = !DILocalVariable(name: "length", scope: !60, file: !2, line: 25, type: !25)
!64 = !DILocalVariable(name: "round", scope: !65, file: !2, line: 26, type: !25)
!65 = distinct !DILexicalBlock(scope: !60, file: !2, line: 26, column: 5)
!66 = !DILocalVariable(name: "text", scope: !67, file: !2, line: 28, type: !35)
!67 = distinct !DILexicalBlock(scope: !68, file: !2, line: 27, column: 5)
!68 = distinct !DILexicalBlock(scope: !65, file: !2, line: 26, column: 5)
!69 = distinct !DIAssignID()
!70 = !DILocation(line: 0, scope: !67)
!71 = !DILocation(line: 0, scope: !60)
!72 = !DILocation(line: 0, scope: !65)
!73 = !DILocation(line: 28, column: 9, scope: !67)
!74 = !DILocation(line: 31, column: 18, scope: !67)
!75 = !DILocation(line: 32, column: 5, scope: !68)
!76 = !DILocation(line: 29, column: 20, scope: !77)
!77 = distinct !DILexicalBlock(scope: !67, file: !2, line: 29, column: 13)
!78 = !DILocation(line: 30, column: 20, scope: !77)
!79 = !DILocation(line: 34, column: 1, scope: !60)
!80 = distinct !DISubprogram(name: "reads_new_buffer_after_success", scope: !2, file: !2, line: 37, type: !23, scopeLine: 38, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !12, retainedNodes: !81)
!81 = !{!82, !83, !84, !86}
!82 = !DILocalVariable(name: "value", arg: 1, scope: !80, file: !2, line: 37, type: !26)
!83 = !DILocalVariable(name: "first", scope: !80, file: !2, line: 39, type: !25)
!84 = !DILocalVariable(name: "round", scope: !85, file: !2, line: 40, type: !25)
!85 = distinct !DILexicalBlock(scope: !80, file: !2, line: 40, column: 5)
!86 = !DILocalVariable(name: "text", scope: !87, file: !2, line: 42, type: !35)
!87 = distinct !DILexicalBlock(scope: !88, file: !2, line: 41, column: 5)
!88 = distinct !DILexicalBlock(scope: !85, file: !2, line: 40, column: 5)
!89 = distinct !DIAssignID()
!90 = !DILocation(line: 0, scope: !87)
!91 = !DILocation(line: 0, scope: !80)
!92 = !DILocation(line: 0, scope: !85)
!93 = !DILocation(line: 42, column: 9, scope: !87)
!94 = !DILocation(line: 45, column: 13, scope: !95)
!95 = distinct !DILexicalBlock(scope: !87, file: !2, line: 45, column: 13)
!96 = !DILocation(line: 45, column: 55, scope: !95)
!97 = !DILocation(line: 47, column: 17, scope: !87)
!98 = !DILocation(line: 48, column: 5, scope: !88)
!99 = !DILocation(line: 44, column: 28, scope: !100)
!100 = distinct !DILexicalBlock(scope: !87, file: !2, line: 43, column: 13)
!101 = !DILocation(line: 44, column: 26, scope: !100)
!102 = !DILocation(line: 44, column: 13, scope: !100)
!103 = !DILocation(line: 50, column: 1, scope: !80)
!104 = distinct !DISubprogram(name: "reads_in_same_lifetime", scope: !2, file: !2, line: 53, type: !23, scopeLine: 54, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !12, retainedNodes: !105)
!105 = !{!106, !107}
!106 = !DILocalVariable(name: "value", arg: 1, scope: !104, file: !2, line: 53, type: !26)
!107 = !DILocalVariable(name: "text", scope: !104, file: !2, line: 55, type: !35)
!108 = distinct !DIAssignID()
!109 = !DILocation(line: 0, scope: !104)
!110 = !DILocation(line: 55, column: 5, scope: !104)
!111 = !DILocation(line: 56, column: 9, scope: !112)
!112 = distinct !DILexicalBlock(scope: !104, file: !2, line: 56, column: 9)
!113 = !DILocation(line: 56, column: 51, scope: !112)
!114 = !DILocation(line: 58, column: 9, scope: !115)
!115 = distinct !DILexicalBlock(scope: !112, file: !2, line: 57, column: 5)
!116 = !DILocation(line: 59, column: 9, scope: !115)
!117 = !DILocation(line: 61, column: 12, scope: !104)
!118 = !DILocation(line: 61, column: 5, scope: !104)
!119 = !DILocation(line: 62, column: 1, scope: !104)
!120 = !DISubprogram(name: "puts", scope: !2, file: !2, line: 2, type: !121, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!121 = !DISubroutineType(types: !122)
!122 = !{!25, !58}
!123 = distinct !DISubprogram(name: "reads_in_each_round", scope: !2, file: !2, line: 65, type: !23, scopeLine: 66, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !12, retainedNodes: !124)
!124 = !{!125, !126, !127, !129}
!125 = !DILocalVariable(name: "value", arg: 1, scope: !123, file: !2, line: 65, type: !26)
!126 = !DILocalVariable(name: "total", scope: !123, file: !2, line: 67, type: !25)
!127 = !DILocalVariable(name: "round", scope: !128, file: !2, line: 68, type: !25)
!128 = distinct !DILexicalBlock(scope: !123, file: !2, line: 68, column: 5)
!129 = !DILocalVariable(name: "text", scope: !130, file: !2, line: 70, type: !35)
!130 = distinct !DILexicalBlock(scope: !131, file: !2, line: 69, column: 5)
!131 = distinct !DILexicalBlock(scope: !128, file: !2, line: 68, column: 5)
!132 = distinct !DIAssignID()
!133 = !DILocation(line: 0, scope: !130)
!134 = !DILocation(line: 0, scope: !123)
!135 = !DILocation(line: 0, scope: !128)
!136 = !DILocation(line: 70, column: 9, scope: !130)
!137 = !DILocation(line: 71, column: 13, scope: !138)
!138 = distinct !DILexicalBlock(scope: !130, file: !2, line: 71, column: 13)
!139 = !DILocation(line: 71, column: 55, scope: !138)
!140 = !DILocation(line: 73, column: 13, scope: !141)
!141 = distinct !DILexicalBlock(scope: !138, file: !2, line: 72, column: 9)
!142 = !DILocation(line: 76, column: 18, scope: !130)
!143 = !DILocation(line: 77, column: 5, scope: !131)
!144 = !DILocation(line: 76, column: 15, scope: !130)
!145 = !DILocation(line: 79, column: 1, scope: !123)
