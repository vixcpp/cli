# Interpreter-to-catalog inventory

Reviewed inventory: **129** components: 12 compiler rules, 39 template rules, 39 runtime rules and 39 CMake classifiers. These are not 129 independent diagnostic identities. Predicate order and specialized suggestions remain in their existing source files. No number is derived from file order or registration order.

Review status for all 129 rows is shown by their code policy below. The 51 compiler/template interpreters remain callable by compatibility and direct rule tests. Ordinary CLI compiler findings no longer consume their general heuristic suggestions: `ErrorHandler.cpp::compiler_identity` selects the evidence-scoped C code, and catalog help supplies guidance for a supported specialized code. A narrowly qualified `UniquePtrCopyRule` explanation remains for generic C0000 when the captured diagnostic explicitly identifies a deleted copy constructor. The installed GCC native, external and direct-source parity cases support it. Clang's captured note in the owner fixture says only that the constructor is deleted, so that case retains the compiler evidence without copy-specific help. C0000 otherwise retains the compiler message and notes without speculative help. This disables unqualified rule interpretations in the ordinary product path while retaining their source and compatibility contract. The C4 review narrowed `NoTypeNamedRule`, `SubstitutionFailureRule` and `InvalidTemplateTemplateArgumentRule`; `DependentTypenameRule` now accepts Clang's explicit form. The changed predicates have direct negative regressions. A direct rule rendering test is not proof that the rule identifies arbitrary GCC/Clang findings correctly.

The 39 runtime interpreters produce interpreted R0000 data; they do not authenticate a sanitizer or own presentation. Actual child sanitizer routes require corroborated invocation evidence and use `SanitizerDiagnostic.cpp` to select supported R1xxx–R3xxx identities or R0000. Process wait status separately supports R4001 and R4002. Ordinary program output never becomes corroborated by matching a rule. An uncorroborated report cannot activate a runtime interpreter, even if its text matches a rule. Their synthetic fixture tests retain compatibility behavior; no claim is made that all 39 have real sanitizer qualification.

The 39 CMake classifiers remain in the explicit CMake-config compatibility and external CMake routes. They preserve first-match priority and have realistic log-snippet regression coverage, including negative lookalikes from earlier narrowing. Wrapper configuration failures may therefore have B0000 even when a nested compiler log contains a compiler error. No classifier receives a new semantic code from log spelling alone, and arbitrary external CMake behavior remains unqualified. The supported Engine-native route does not call them.

| Component | Source / predicate authority | Code policy |
|---|---|---|
| `CoutNotDeclaredRule` | [rules/CoutNotDeclaredRule.cpp](../../../src/errors/rules/CoutNotDeclaredRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `DanglingStringViewRule` | [rules/DanglingStringViewRule.cpp](../../../src/errors/rules/DanglingStringViewRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `DeleteMismatchRule` | [rules/DeleteMismatchRule.cpp](../../../src/errors/rules/DeleteMismatchRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `HeaderNotFoundRule` | [rules/HeaderNotFoundRule.cpp](../../../src/errors/rules/HeaderNotFoundRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `MissingSemicolonRule` | [rules/MissingSemicolonRule.cpp](../../../src/errors/rules/MissingSemicolonRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `ProcessNullptrAmbiguityRule` | [rules/ProcessNullptrAmbiguityRule.cpp](../../../src/errors/rules/ProcessNullptrAmbiguityRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `ReturnLocalRefRule` | [rules/ReturnLocalRefRule.cpp](../../../src/errors/rules/ReturnLocalRefRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `SharedPtrRawPtrMisuseRule` | [rules/SharedPtrRawPtrMisuseRule.cpp](../../../src/errors/rules/SharedPtrRawPtrMisuseRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `UniquePtrCopyRule` | [rules/UniquePtrCopyRule.cpp](../../../src/errors/rules/UniquePtrCopyRule.cpp) | Narrow C0000 help exception: explicit deleted copy-constructor evidence; real GCC parity and negative Clang/other-deleted-operation checks |
| `UseAfterMoveRule` | [rules/UseAfterMoveRule.cpp](../../../src/errors/rules/UseAfterMoveRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `UseOfUninitializedRule` | [rules/UseOfUninitializedRule.cpp](../../../src/errors/rules/UseOfUninitializedRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `VectorOstreamRule` | [rules/VectorOstreamRule.cpp](../../../src/errors/rules/VectorOstreamRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `AllocatorValueTypeMismatchRule` | [template/AllocatorValueTypeMismatchRule.cpp](../../../src/errors/template/AllocatorValueTypeMismatchRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `AmbiguousOverloadRule` | [template/AmbiguousOverloadRule.cpp](../../../src/errors/template/AmbiguousOverloadRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `BadOverrideRule` | [template/BadOverrideRule.cpp](../../../src/errors/template/BadOverrideRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `ConceptConstraintFailureRule` | [template/ConceptConstraintFailureRule.cpp](../../../src/errors/template/ConceptConstraintFailureRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `ConstQualifierRule` | [template/ConstQualifierRule.cpp](../../../src/errors/template/ConstQualifierRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `ConstexprEvaluationFailureRule` | [template/ConstexprEvaluationFailureRule.cpp](../../../src/errors/template/ConstexprEvaluationFailureRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `CoroutineReturnTypeRule` | [template/CoroutineReturnTypeRule.cpp](../../../src/errors/template/CoroutineReturnTypeRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `CtadFailureRule` | [template/CtadFailureRule.cpp](../../../src/errors/template/CtadFailureRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `DeletedFunctionRule` | [template/DeletedFunctionRule.cpp](../../../src/errors/template/DeletedFunctionRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `DependentTypenameRule` | [template/DependentTypenameRule.cpp](../../../src/errors/template/DependentTypenameRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `InaccessibleMemberRule` | [template/InaccessibleMemberRule.cpp](../../../src/errors/template/InaccessibleMemberRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `IncompleteTypeRule` | [template/IncompleteTypeRule.cpp](../../../src/errors/template/IncompleteTypeRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `InvalidAwaitableRule` | [template/InvalidAwaitableRule.cpp](../../../src/errors/template/InvalidAwaitableRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `InvalidDowncastRule` | [template/InvalidDowncastRule.cpp](../../../src/errors/template/InvalidDowncastRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `InvalidInitializerListRule` | [template/InvalidInitializerListRule.cpp](../../../src/errors/template/InvalidInitializerListRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `InvalidPromiseTypeRule` | [template/InvalidPromiseTypeRule.cpp](../../../src/errors/template/InvalidPromiseTypeRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `InvalidReferenceBindingRule` | [template/InvalidReferenceBindingRule.cpp](../../../src/errors/template/InvalidReferenceBindingRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `InvalidTemplateTemplateArgumentRule` | [template/InvalidTemplateTemplateArgumentRule.cpp](../../../src/errors/template/InvalidTemplateTemplateArgumentRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `InvalidUseOfVoidRule` | [template/InvalidUseOfVoidRule.cpp](../../../src/errors/template/InvalidUseOfVoidRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `LambdaCaptureLifetimeRule` | [template/LambdaCaptureLifetimeRule.cpp](../../../src/errors/template/LambdaCaptureLifetimeRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `MissingBeginEndRule` | [template/MissingBeginEndRule.cpp](../../../src/errors/template/MissingBeginEndRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `MissingCoReturnRule` | [template/MissingCoReturnRule.cpp](../../../src/errors/template/MissingCoReturnRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `MoveOnlyCopyRule` | [template/MoveOnlyCopyRule.cpp](../../../src/errors/template/MoveOnlyCopyRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `NarrowingConversionRule` | [template/NarrowingConversionRule.cpp](../../../src/errors/template/NarrowingConversionRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `NoMatchingOverloadWithConstraintsRule` | [template/NoMatchingOverloadWithConstraintsRule.cpp](../../../src/errors/template/NoMatchingOverloadWithConstraintsRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `NoMemberAwaitReadyRule` | [template/NoMemberAwaitReadyRule.cpp](../../../src/errors/template/NoMemberAwaitReadyRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `NoMemberAwaitResumeRule` | [template/NoMemberAwaitResumeRule.cpp](../../../src/errors/template/NoMemberAwaitResumeRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `NoMemberAwaitSuspendRule` | [template/NoMemberAwaitSuspendRule.cpp](../../../src/errors/template/NoMemberAwaitSuspendRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `NoTypeNamedRule` | [template/NoTypeNamedRule.cpp](../../../src/errors/template/NoTypeNamedRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `NoViableConversionRule` | [template/NoViableConversionRule.cpp](../../../src/errors/template/NoViableConversionRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `NonVirtualDestructorDeleteRule` | [template/NonVirtualDestructorDeleteRule.cpp](../../../src/errors/template/NonVirtualDestructorDeleteRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `ObjectSlicingRule` | [template/ObjectSlicingRule.cpp](../../../src/errors/template/ObjectSlicingRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `OperatorNotFoundRule` | [template/OperatorNotFoundRule.cpp](../../../src/errors/template/OperatorNotFoundRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `PrivateConstructorRule` | [template/PrivateConstructorRule.cpp](../../../src/errors/template/PrivateConstructorRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `RequiresExpressionFailureRule` | [template/RequiresExpressionFailureRule.cpp](../../../src/errors/template/RequiresExpressionFailureRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `StaticAssertFailureRule` | [template/StaticAssertFailureRule.cpp](../../../src/errors/template/StaticAssertFailureRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `SubstitutionFailureRule` | [template/SubstitutionFailureRule.cpp](../../../src/errors/template/SubstitutionFailureRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `TemplateArgumentMismatchRule` | [template/TemplateArgumentMismatchRule.cpp](../../../src/errors/template/TemplateArgumentMismatchRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `TupleVariantAccessRule` | [template/TupleVariantAccessRule.cpp](../../../src/errors/template/TupleVariantAccessRule.cpp) | Compatibility-only interpretation; ordinary CLI uses catalog evidence and help |
| `AbortRule` | [runtime/AbortRule.cpp](../../../src/errors/runtime/AbortRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `AddressAlreadyInUseRule` | [runtime/AddressAlreadyInUseRule.cpp](../../../src/errors/runtime/AddressAlreadyInUseRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `BadVariantAccessRule` | [runtime/BadVariantAccessRule.cpp](../../../src/errors/runtime/BadVariantAccessRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `BrokenPipeRule` | [runtime/BrokenPipeRule.cpp](../../../src/errors/runtime/BrokenPipeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `BufferOverflowRule` | [runtime/BufferOverflowRule.cpp](../../../src/errors/runtime/BufferOverflowRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `ConditionVariableMisuseRule` | [runtime/ConditionVariableMisuseRule.cpp](../../../src/errors/runtime/ConditionVariableMisuseRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `ConfigParseRuntimeRule` | [runtime/ConfigParseRuntimeRule.cpp](../../../src/errors/runtime/ConfigParseRuntimeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `DataRaceRule` | [runtime/DataRaceRule.cpp](../../../src/errors/runtime/DataRaceRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `DeadlockRule` | [runtime/DeadlockRule.cpp](../../../src/errors/runtime/DeadlockRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `DetachedThreadLifetimeRule` | [runtime/DetachedThreadLifetimeRule.cpp](../../../src/errors/runtime/DetachedThreadLifetimeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `DivisionByZeroRule` | [runtime/DivisionByZeroRule.cpp](../../../src/errors/runtime/DivisionByZeroRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `DoubleFreeRule` | [runtime/DoubleFreeRule.cpp](../../../src/errors/runtime/DoubleFreeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `EmptyContainerFrontBackRule` | [runtime/EmptyContainerFrontBackRule.cpp](../../../src/errors/runtime/EmptyContainerFrontBackRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `FilesystemRuntimeRule` | [runtime/FilesystemRuntimeRule.cpp](../../../src/errors/runtime/FilesystemRuntimeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `FuturePromiseRule` | [runtime/FuturePromiseRule.cpp](../../../src/errors/runtime/FuturePromiseRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `IntegerOverflowRule` | [runtime/IntegerOverflowRule.cpp](../../../src/errors/runtime/IntegerOverflowRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `InvalidCastRule` | [runtime/InvalidCastRule.cpp](../../../src/errors/runtime/InvalidCastRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `InvalidFreeRule` | [runtime/InvalidFreeRule.cpp](../../../src/errors/runtime/InvalidFreeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `InvalidIteratorDereferenceRule` | [runtime/InvalidIteratorDereferenceRule.cpp](../../../src/errors/runtime/InvalidIteratorDereferenceRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `IteratorInvalidationRule` | [runtime/IteratorInvalidationRule.cpp](../../../src/errors/runtime/IteratorInvalidationRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `JsonParseRuntimeRule` | [runtime/JsonParseRuntimeRule.cpp](../../../src/errors/runtime/JsonParseRuntimeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `MemoryLeakRule` | [runtime/MemoryLeakRule.cpp](../../../src/errors/runtime/MemoryLeakRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `MisalignedAccessRule` | [runtime/MisalignedAccessRule.cpp](../../../src/errors/runtime/MisalignedAccessRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `MutexMisuseRule` | [runtime/MutexMisuseRule.cpp](../../../src/errors/runtime/MutexMisuseRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `NullPointerRule` | [runtime/NullPointerRule.cpp](../../../src/errors/runtime/NullPointerRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `OutOfRangeAccessRule` | [runtime/OutOfRangeAccessRule.cpp](../../../src/errors/runtime/OutOfRangeAccessRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `PermissionDeniedRule` | [runtime/PermissionDeniedRule.cpp](../../../src/errors/runtime/PermissionDeniedRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `PureVirtualCallRule` | [runtime/PureVirtualCallRule.cpp](../../../src/errors/runtime/PureVirtualCallRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `ResourceNotFoundRule` | [runtime/ResourceNotFoundRule.cpp](../../../src/errors/runtime/ResourceNotFoundRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `SegfaultRule` | [runtime/SegfaultRule.cpp](../../../src/errors/runtime/SegfaultRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `SpanLifetimeRule` | [runtime/SpanLifetimeRule.cpp](../../../src/errors/runtime/SpanLifetimeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `StackOverflowRule` | [runtime/StackOverflowRule.cpp](../../../src/errors/runtime/StackOverflowRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `StringViewDanglingRuntimeRule` | [runtime/StringViewDanglingRuntimeRule.cpp](../../../src/errors/runtime/StringViewDanglingRuntimeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `ThreadCreationFailureRule` | [runtime/ThreadCreationFailureRule.cpp](../../../src/errors/runtime/ThreadCreationFailureRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `ThreadJoinableRule` | [runtime/ThreadJoinableRule.cpp](../../../src/errors/runtime/ThreadJoinableRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `TimeoutRuntimeRule` | [runtime/TimeoutRuntimeRule.cpp](../../../src/errors/runtime/TimeoutRuntimeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `UncaughtExceptionRuntimeRule` | [runtime/UncaughtExceptionRuntimeRule.cpp](../../../src/errors/runtime/UncaughtExceptionRuntimeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `UninitializedMemoryRule` | [runtime/UninitializedMemoryRule.cpp](../../../src/errors/runtime/UninitializedMemoryRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `UseAfterFreeRule` | [runtime/UseAfterFreeRule.cpp](../../../src/errors/runtime/UseAfterFreeRule.cpp) | R0000 interpreted data; corroborated sanitizer adapter separate |
| `handle_unknown_ninja_target` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleCacheMismatch` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleCorruptedCache` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleMissingCMakeLists` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B1001 |
| `handleCompilerNotFound` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | T1001 |
| `handleMissingBuildTool` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleCompilerTestFailed` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleUnsupportedCxxStandard` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleCMakeVersion` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleCMakeSyntaxError` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleCMakePolicy` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleDependencyVersionMismatch` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handlePackageNotFound` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleBrokenImportedTarget` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleMissingSubmoduleSource` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleMissingSourceFile` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleMissingGeneratedFile` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleMissingLinkTarget` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleInstallExportMissingDependency` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleInstallPathError` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleFetchContentError` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleInvalidPreset` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handlePermissionDenied` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleGeneratorMismatch` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleInvalidCMakeConfiguration` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleMissingHeader` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | C1001 |
| `handleCppCompileError` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | C0000 |
| `handleBuildToolSharedLibraryMissing` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleMissingLinkedLibrary` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleMultipleDefinition` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | L2001 |
| `handleArchitectureMismatch` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleUndefinedSymbol` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | L1001 |
| `handleUnknownGenerator` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleMissingCMakeModule` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleDuplicateTarget` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handlePropertyOnNonexistentTarget` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleToolchainNotFound` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleMissingVixDepsCMake` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
| `handleGenericCMakeError` | [CMakeBuildErrors.cpp](../../../src/errors/build/CMakeBuildErrors.cpp) | B0000 |
