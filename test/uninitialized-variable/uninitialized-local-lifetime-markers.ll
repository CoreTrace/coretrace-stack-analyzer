; SPDX-License-Identifier: Apache-2.0
; Reads of a local whose lifetime starts or ends again, in optimized IR where a local of a loop
; body is used again in the next round as one piece of code, between llvm.lifetime.end and
; llvm.lifetime.start. Read by check_uninitialized_lifetime_markers in run_test.py. Made from the
; source below with
;   clang --target=x86_64-unknown-linux-gnu -O2 -g -fno-discard-value-names \
;         -fdebug-compilation-dir=/tmp/coretrace-stack-analyzer/test/uninitialized-variable \
;         -emit-llvm -S
;
; void fill(char* out);
;
; /* A later round reads its new buffer, which only the round before had filled. */
; int reads_new_buffer_after_fill(void)
; {
;     int filled = 0;
;     for (int round = 0; round < 2; ++round)
;     {
;         char text[32];
;         if (filled)
;             return text[2];
;         fill(text);
;         filled = 1;
;     }
;     return 0;
; }
;
; /* Each round fills its own buffer before reading it. */
; int reads_filled_buffer_in_each_round(void)
; {
;     int total = 0;
;     for (int round = 0; round < 2; ++round)
;     {
;         char text[32];
;         fill(text);
;         total += text[2];
;     }
;     return total;
; }
;
; /* The buffer is read through a pointer once its scope has ended. */
; int reads_buffer_after_its_lifetime(void)
; {
;     char* kept;
;     {
;         char text[32];
;         fill(text);
;         kept = text;
;     }
;     return kept[2];
; }

; ModuleID = 'uninitialized-local-lifetime-markers.c'
source_filename = "uninitialized-local-lifetime-markers.c"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; Function Attrs: nounwind uwtable
define dso_local range(i32 -128, 128) i32 @reads_new_buffer_after_fill() local_unnamed_addr #0 !dbg !10 {
cleanup1:
  %text = alloca [32 x i8], align 16, !DIAssignID !25
    #dbg_assign(i1 undef, !18, !DIExpression(), !25, ptr %text, !DIExpression(), !26)
    #dbg_value(i32 poison, !15, !DIExpression(), !27)
    #dbg_value(i32 0, !16, !DIExpression(), !28)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !29
  call void @fill(ptr noundef nonnull %text) #3, !dbg !30
    #dbg_value(i32 1, !15, !DIExpression(), !27)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !31
    #dbg_value(i32 poison, !15, !DIExpression(), !27)
    #dbg_value(i32 1, !16, !DIExpression(), !28)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !29
  %arrayidx = getelementptr inbounds nuw i8, ptr %text, i64 2, !dbg !32
  %0 = load i8, ptr %arrayidx, align 2, !dbg !32, !tbaa !34
    #dbg_value(i32 1, !15, !DIExpression(), !27)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !31
  %conv = sext i8 %0 to i32, !dbg !32
  ret i32 %conv, !dbg !37
}

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p0(i64 immarg, ptr nocapture) #1

declare !dbg !38 void @fill(ptr noundef) local_unnamed_addr #2

; Function Attrs: mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p0(i64 immarg, ptr nocapture) #1

; Function Attrs: nounwind uwtable
define dso_local range(i32 -256, 255) i32 @reads_filled_buffer_in_each_round() local_unnamed_addr #0 !dbg !42 {
entry:
  %text = alloca [32 x i8], align 16, !DIAssignID !50
    #dbg_assign(i1 undef, !47, !DIExpression(), !50, ptr %text, !DIExpression(), !51)
    #dbg_value(i32 0, !44, !DIExpression(), !52)
    #dbg_value(i32 0, !45, !DIExpression(), !53)
  %arrayidx = getelementptr inbounds nuw i8, ptr %text, i64 2
    #dbg_value(i32 0, !45, !DIExpression(), !53)
    #dbg_value(i32 0, !44, !DIExpression(), !52)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !54
  call void @fill(ptr noundef nonnull %text) #3, !dbg !55
  %0 = load i8, ptr %arrayidx, align 2, !dbg !56, !tbaa !34
  %conv = sext i8 %0 to i32, !dbg !56
    #dbg_value(i32 %conv, !44, !DIExpression(), !52)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !57
    #dbg_value(i32 1, !45, !DIExpression(), !53)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !54
  call void @fill(ptr noundef nonnull %text) #3, !dbg !55
  %1 = load i8, ptr %arrayidx, align 2, !dbg !56, !tbaa !34
  %conv.1 = sext i8 %1 to i32, !dbg !56
  %add.1 = add nsw i32 %conv, %conv.1, !dbg !58
    #dbg_value(i32 %add.1, !44, !DIExpression(), !52)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !57
    #dbg_value(i32 2, !45, !DIExpression(), !53)
  ret i32 %add.1, !dbg !59
}

; Function Attrs: nounwind uwtable
define dso_local range(i32 -128, 128) i32 @reads_buffer_after_its_lifetime() local_unnamed_addr #0 !dbg !60 {
entry:
  %text = alloca [32 x i8], align 16, !DIAssignID !65
    #dbg_assign(i1 undef, !63, !DIExpression(), !65, ptr %text, !DIExpression(), !66)
  call void @llvm.lifetime.start.p0(i64 32, ptr nonnull %text) #3, !dbg !67
  call void @fill(ptr noundef nonnull %text) #3, !dbg !68
    #dbg_value(ptr %text, !62, !DIExpression(), !69)
  call void @llvm.lifetime.end.p0(i64 32, ptr nonnull %text) #3, !dbg !70
  %arrayidx = getelementptr inbounds nuw i8, ptr %text, i64 2, !dbg !71
  %0 = load i8, ptr %arrayidx, align 2, !dbg !71, !tbaa !34
  %conv = sext i8 %0 to i32, !dbg !71
  ret i32 %conv, !dbg !72
}

attributes #0 = { nounwind uwtable "min-legal-vector-width"="0" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #1 = { mustprogress nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #2 = { "no-trapping-math"="true" "stack-protector-buffer-size"="8" "target-cpu"="x86-64" "target-features"="+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87" "tune-cpu"="generic" }
attributes #3 = { nounwind }

!llvm.dbg.cu = !{!0}
!llvm.module.flags = !{!2, !3, !4, !5, !6, !7, !8}
!llvm.ident = !{!9}

!0 = distinct !DICompileUnit(language: DW_LANG_C11, file: !1, producer: "Homebrew clang version 20.1.2", isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug, splitDebugInlining: false, nameTableKind: None)
!1 = !DIFile(filename: "uninitialized-local-lifetime-markers.c", directory: "/tmp/coretrace-stack-analyzer/test/uninitialized-variable", checksumkind: CSK_MD5, checksum: "f4724357a34565a31ff960744321b3ee")
!2 = !{i32 7, !"Dwarf Version", i32 5}
!3 = !{i32 2, !"Debug Info Version", i32 3}
!4 = !{i32 1, !"wchar_size", i32 4}
!5 = !{i32 8, !"PIC Level", i32 2}
!6 = !{i32 7, !"PIE Level", i32 2}
!7 = !{i32 7, !"uwtable", i32 2}
!8 = !{i32 7, !"debug-info-assignment-tracking", i1 true}
!9 = !{!"Homebrew clang version 20.1.2"}
!10 = distinct !DISubprogram(name: "reads_new_buffer_after_fill", scope: !1, file: !1, line: 4, type: !11, scopeLine: 5, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !14)
!11 = !DISubroutineType(types: !12)
!12 = !{!13}
!13 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!14 = !{!15, !16, !18}
!15 = !DILocalVariable(name: "filled", scope: !10, file: !1, line: 6, type: !13)
!16 = !DILocalVariable(name: "round", scope: !17, file: !1, line: 7, type: !13)
!17 = distinct !DILexicalBlock(scope: !10, file: !1, line: 7, column: 5)
!18 = !DILocalVariable(name: "text", scope: !19, file: !1, line: 9, type: !21)
!19 = distinct !DILexicalBlock(scope: !20, file: !1, line: 8, column: 5)
!20 = distinct !DILexicalBlock(scope: !17, file: !1, line: 7, column: 5)
!21 = !DICompositeType(tag: DW_TAG_array_type, baseType: !22, size: 256, elements: !23)
!22 = !DIBasicType(name: "char", size: 8, encoding: DW_ATE_signed_char)
!23 = !{!24}
!24 = !DISubrange(count: 32)
!25 = distinct !DIAssignID()
!26 = !DILocation(line: 0, scope: !19)
!27 = !DILocation(line: 0, scope: !10)
!28 = !DILocation(line: 0, scope: !17)
!29 = !DILocation(line: 9, column: 9, scope: !19)
!30 = !DILocation(line: 12, column: 9, scope: !19)
!31 = !DILocation(line: 14, column: 5, scope: !20)
!32 = !DILocation(line: 11, column: 20, scope: !33)
!33 = distinct !DILexicalBlock(scope: !19, file: !1, line: 10, column: 13)
!34 = !{!35, !35, i64 0}
!35 = !{!"omnipotent char", !36, i64 0}
!36 = !{!"Simple C/C++ TBAA"}
!37 = !DILocation(line: 16, column: 1, scope: !10)
!38 = !DISubprogram(name: "fill", scope: !1, file: !1, line: 1, type: !39, flags: DIFlagPrototyped, spFlags: DISPFlagOptimized)
!39 = !DISubroutineType(types: !40)
!40 = !{null, !41}
!41 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !22, size: 64)
!42 = distinct !DISubprogram(name: "reads_filled_buffer_in_each_round", scope: !1, file: !1, line: 19, type: !11, scopeLine: 20, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !43)
!43 = !{!44, !45, !47}
!44 = !DILocalVariable(name: "total", scope: !42, file: !1, line: 21, type: !13)
!45 = !DILocalVariable(name: "round", scope: !46, file: !1, line: 22, type: !13)
!46 = distinct !DILexicalBlock(scope: !42, file: !1, line: 22, column: 5)
!47 = !DILocalVariable(name: "text", scope: !48, file: !1, line: 24, type: !21)
!48 = distinct !DILexicalBlock(scope: !49, file: !1, line: 23, column: 5)
!49 = distinct !DILexicalBlock(scope: !46, file: !1, line: 22, column: 5)
!50 = distinct !DIAssignID()
!51 = !DILocation(line: 0, scope: !48)
!52 = !DILocation(line: 0, scope: !42)
!53 = !DILocation(line: 0, scope: !46)
!54 = !DILocation(line: 24, column: 9, scope: !48)
!55 = !DILocation(line: 25, column: 9, scope: !48)
!56 = !DILocation(line: 26, column: 18, scope: !48)
!57 = !DILocation(line: 27, column: 5, scope: !49)
!58 = !DILocation(line: 26, column: 15, scope: !48)
!59 = !DILocation(line: 28, column: 5, scope: !42)
!60 = distinct !DISubprogram(name: "reads_buffer_after_its_lifetime", scope: !1, file: !1, line: 32, type: !11, scopeLine: 33, flags: DIFlagPrototyped | DIFlagAllCallsDescribed, spFlags: DISPFlagDefinition | DISPFlagOptimized, unit: !0, retainedNodes: !61)
!61 = !{!62, !63}
!62 = !DILocalVariable(name: "kept", scope: !60, file: !1, line: 34, type: !41)
!63 = !DILocalVariable(name: "text", scope: !64, file: !1, line: 36, type: !21)
!64 = distinct !DILexicalBlock(scope: !60, file: !1, line: 35, column: 5)
!65 = distinct !DIAssignID()
!66 = !DILocation(line: 0, scope: !64)
!67 = !DILocation(line: 36, column: 9, scope: !64)
!68 = !DILocation(line: 37, column: 9, scope: !64)
!69 = !DILocation(line: 0, scope: !60)
!70 = !DILocation(line: 39, column: 5, scope: !60)
!71 = !DILocation(line: 40, column: 12, scope: !60)
!72 = !DILocation(line: 40, column: 5, scope: !60)
