/* The records in the sections and program tables of BUNAOT01 images, for the C parser of IDA. gen_abi.py puts them into
   src/aot_abi.inc. No record has padding that is not written down. They are the same in formats 6 and 8.
   From aot/image/AOTImageFormat.h, AOTImageText.h, AOTWasmInterface.h, aot/object, aot/runtime/AOT*Data.h and AOTRegExpRecord.h. */
struct __attribute__((packed)) AOTNumber24 { unsigned char bytes[3]; };
struct AOTSlotData { unsigned int offset : 24; AOTSlotRepresentation representation : 8; };

/* ---- sections ---- */
struct AOTInnerEntry { unsigned int codeOffset; unsigned int function; };
struct AOTFrame { unsigned int calleeSaveRegisters; unsigned __int16 calleeSavesStart; unsigned __int16 frameSizeInUnits; };
enum AOTStringImplFlags : unsigned int { AOTStringIs8Bit = 0x4, AOTStringDidReportCost = 0x8, AOTStringIsAtom = 0x10, AOTStringIsSymbol = 0x20, AOTStringNeverAtomize = 0x40, AOTStringIsInImage = 0x80 };
struct AOTStringHeader { unsigned int refCount; unsigned int length; const void *characters; unsigned int hashAndFlags; unsigned int unused; };
struct AOTStringRecord { unsigned int rangeOrIndex; unsigned int hashAndFlags; };
// Bit 30 was isShorterThanTwo before format 10, which leaves it unused.
struct AOTStringWord { unsigned int number : 24; unsigned int is16Bit : 1; unsigned int isAtom : 1; unsigned int hasIdentifierNumber : 1; unsigned int hasNoHeader : 1; unsigned int hasText : 1; unsigned int hasListedHash : 1; unsigned int isShorterThanTwo : 1; unsigned int isCoded : 1; };
struct AOTPlacedString { unsigned int length : 7; unsigned int offset : 25; };
struct AOTIdentifierByte { unsigned __int8 kind : 3; unsigned __int8 nameClassOrSymbol : 5; };
struct AOTOtherIdentifier { unsigned int number; unsigned int textPlusOne; };
struct AOTRegExpFlags { unsigned __int16 hasIndices : 1; unsigned __int16 global : 1; unsigned __int16 ignoreCase : 1; unsigned __int16 multiline : 1; unsigned __int16 dotAll : 1; unsigned __int16 unicode : 1; unsigned __int16 unicodeSets : 1; unsigned __int16 sticky : 1; unsigned __int16 unused : 8; };
struct AOTRegExp {
  unsigned int pattern; unsigned int atom; unsigned int codeFor8Bit; unsigned int codeFor16Bit; unsigned int numSubpatterns; unsigned int minimumSize; unsigned int details;
  AOTRegExpFlags flags;
  unsigned __int8 form : 2; unsigned __int8 isLiteral : 1; unsigned __int8 sourceIsPattern : 1; unsigned __int8 hasNamedGroups : 1; unsigned __int8 hasCodeFor8BitSubjectsAlone : 1; unsigned __int8 handsLongSearchesOver : 1; unsigned __int8 hasFirstCharacters : 1;
  unsigned __int8 specificPattern;
};
struct AOTRegExpHash { unsigned int hash; unsigned int record; };
struct AOTRegExpNamedGroups { unsigned int numDuplicateNamedCaptureGroups; unsigned int numberOfCaptureGroupNames; unsigned int numberOfNamedGroups; unsigned int numberOfWords; };
struct AOTRegExpCharacterSet { unsigned __int64 bits[4]; unsigned int firstWideRange; unsigned int wideRangeCount : 31; unsigned int invertsWideRanges : 1; };
struct AOTCharacterRange { unsigned int begin; unsigned int end; };
struct AOTMatcherHeader { unsigned int maxLength; unsigned int record; };
struct AOTStubAddress { unsigned __int64 key; unsigned int offset; unsigned int usesCallConvention; };
struct AOTStubReturnSite { unsigned int offset; unsigned __int8 kind; unsigned __int8 padding[3]; };
struct AOTFFIDirectory { unsigned int invoke; unsigned int callbackContext; unsigned int callbackContextSize; unsigned int numberOfCallbackEntries; };
struct AOTWasmDirectory { unsigned int numberOfModules; unsigned int numberOfDeclinedModules; unsigned int catchRunway; unsigned int faultWithoutFrame; };
struct AOTWasmModule {
  unsigned __int8 digest[20]; unsigned int sourceSize; unsigned int numberOfFunctions; unsigned int numberOfImportedFunctions; unsigned int functions[2]; unsigned int handlers; unsigned int importStubs;
  unsigned int javaScriptImportStubs; unsigned int savedRegisters; unsigned int numberOfJSEntrypoints; unsigned int jsEntrypoints; unsigned int usesVectors; unsigned int framelessRanges; unsigned int numberOfFramelessRanges; unsigned int unused;
};
struct AOTWasmDeclinedModule { unsigned __int8 digest[20]; unsigned int sourceSize; };
struct AOTWasmFunction { unsigned int entry; unsigned int size; unsigned int firstHandler; unsigned int numberOfHandlers; unsigned __int16 savedRegisters; unsigned __int8 usesVectors; unsigned __int8 unused; };
struct AOTWasmHandler { unsigned int type; unsigned int start; unsigned int end; unsigned int tryDepth; unsigned int exceptionIndexOrDelegateTarget; unsigned int code; };
struct AOTWasmJSEntrypoint { unsigned int type; unsigned int code; };
struct AOTWasmSavedRegisters { unsigned __int64 registers; int offsetOfFirst; unsigned int unused; };
struct AOTWasmFramelessRange { unsigned int begin; unsigned int end; };

/* ---- program tables ---- */
struct AOTTypeSite { unsigned int site; unsigned int module; unsigned int position; unsigned int kind : 8; unsigned int text : 24; };
struct AOTShapeTest { unsigned int last; unsigned int count; unsigned int bitSetOffset; };
struct AOTLayoutSet { AOTShapeTest members; unsigned int name; };
struct __attribute__((packed)) AOTAllocationRow { AOTNumber24 shape; AOTNumber24 form; };
struct __attribute__((packed)) AOTAllocation { unsigned __int16 halvesOfOrderWord[2]; AOTNumber24 shape; unsigned __int8 isBornUnfinished : 1; unsigned __int8 isConstructed : 1; unsigned __int8 highBitsOfSizeInWords : 6; unsigned __int16 lowBitsOfSizeInWords; };
struct __attribute__((packed)) AOTConstructedAllocation { AOTNumber24 allocation; AOTNumber24 constructedBy; };
struct AOTMethodTableDependent { unsigned int guardBit; unsigned int distanceToEntry; unsigned int selector; };
struct AOTClassGuardCount { unsigned int guardBit; unsigned int offsetOfCount; };
struct AOTClassBelowWithGuardOfName { unsigned int name; unsigned int classAndSide; };
struct AOTAssignedMember { unsigned int classAndSide; unsigned int name; unsigned int guardBit; unsigned int method; unsigned int getter; unsigned int setter; unsigned int holdsValue; };
struct AOTClosurePropertyName { unsigned int function; unsigned int name; };
struct AOTAddedPrototypeName { unsigned int classLayout; unsigned int name; };
struct AOTFieldGetter { unsigned int function; unsigned int field; unsigned int answeredName; };
struct AOTReturnedCapture { unsigned int closureNumberPlusOne : 22; unsigned int base : 10; unsigned int offset : 24; unsigned int form : 8; };
struct AOTFunctionKind { unsigned __int16 closuresGetOnlyListedNames : 1; unsigned __int16 prototypePropertyStaysAsMade : 1; unsigned __int16 isOfRuntimeFunction : 1; unsigned __int16 isSlim : 1; unsigned __int16 isAsync : 1; unsigned __int16 isGenerator : 1; unsigned __int16 takesNewTarget : 1; unsigned __int16 isCommonJSModule : 1; unsigned __int16 isInRuntimeModule : 1; unsigned __int16 accessorKind : 2; unsigned __int16 isConstructor : 1; unsigned __int16 callableKind : 2; unsigned __int16 isDerivedConstructor : 1; unsigned __int16 hasInferredName : 1; };
struct AOTFunctionTrace { unsigned __int16 visibilityBits : 2; unsigned __int16 builtinKindBits : 2; unsigned __int16 codeTypeBits : 2; unsigned __int16 rejectsOnThrow : 1; unsigned __int16 isStrict : 1; unsigned __int16 isConstructor : 1; unsigned __int16 isAsync : 1; unsigned __int16 isNamedByOwner : 1; unsigned __int16 isNakedConstructor : 1; unsigned __int16 implementsBuiltin : 1; unsigned __int16 isNamedByComputedKey : 1; unsigned __int16 makesPromiseOfCall : 1; unsigned __int16 closuresAreSaidNeverToReachUnseenCode : 1; };
struct AOTFunctionRecord { AOTFunctionKind kind; AOTFunctionTrace trace; };
struct AOTUnsharedFunctionRecord { unsigned int function; AOTFunctionRecord record; };
struct AOTImplementedBuiltin { unsigned int function; unsigned int builtin; };
struct AOTClosureFacts { AOTFunctionKind kind; unsigned __int8 length; unsigned __int8 captureCounts; };
struct __attribute__((packed)) AOTFunctionWithLargeCounts { AOTNumber24 function; unsigned __int8 references; unsigned __int8 captures; unsigned __int8 bytesOfLength[2]; };
struct AOTFunctionSources { unsigned int numberOfEntries; unsigned int entriesOffset; unsigned int sourceOffset; unsigned int sourceSize; };
struct __attribute__((packed)) AOTFunctionSourceEntry { AOTNumber24 function; unsigned int start; unsigned int end; };
struct AOTQuotedSourceGroup { unsigned int module; unsigned int line; unsigned int column; unsigned int offsetOfRows; };
struct AOTConstructor { unsigned int function; unsigned int layoutIndex; };
struct AOTConstructEntrypoint { unsigned int function; unsigned int constructEntrypoint : 31; unsigned int allocatesThis : 1; };
struct AOTStaticsLayout { unsigned int distanceFromArrayProfileToLastArray; };
struct AOTStaticsRun { unsigned int firstWord; unsigned int numberOfWords; unsigned int lowBits; unsigned int highBits; };
struct AOTStaticsRange { unsigned int offset; unsigned int size; };
struct AOTFunctionVariable { unsigned int offset; unsigned int function; };
struct __attribute__((packed)) AOTModule {
  unsigned int publicPathOrName; AOTNumber24 directory; unsigned __int8 charactersInFrontOfDisplayPath; AOTSlotData value; unsigned __int16 flags;
  unsigned __int8 kind : 3; unsigned __int8 externalKind : 1; unsigned __int8 exportRule : 2; unsigned __int8 requireResult : 2;
  AOTNumber24 body; AOTNumber24 referrerRuntimeModuleOrLoadGroup; AOTNumber24 firstRequest; AOTNumber24 firstExport; AOTNumber24 firstSyntheticExport; AOTNumber24 firstRequiredName; AOTNumber24 firstLinkRequest; AOTNumber24 firstEvaluationRequest;
  unsigned __int8 hasInstalledPositions : 1; unsigned __int8 loadedByLoader : 1; unsigned __int8 wrapsCommonJSModule : 1; unsigned __int8 importedByModule : 1; unsigned __int8 importedWhileItRunsOrAsNamespace : 1; unsigned __int8 wrappedByFacade : 1; unsigned __int8 evictableOrRejectsOverride : 1; unsigned __int8 throwsAtLoadOrIsReloadable : 1;
};
struct __attribute__((packed)) AOTModuleDirectory { AOTNumber24 parent; AOTNumber24 name; };
struct __attribute__((packed)) AOTModuleDisplayPath { AOTNumber24 module; AOTNumber24 path; };
struct __attribute__((packed)) AOTModuleRequest { unsigned __int8 targetBytes[2]; unsigned __int8 highBitsOfTarget : 4; unsigned __int8 isHoisted : 1; unsigned __int8 isDeferred : 1; unsigned __int8 isDynamicStarExport : 1; unsigned __int8 isRequire : 1; };
struct AOTLinkPlanStep { unsigned int module : 31; unsigned int resolvesNames : 1; };
struct AOTModuleExport { unsigned int name : 24; unsigned int kindBits : 3; unsigned int isHiddenUntilInitialized : 1; unsigned int staysIn : 1; unsigned int isReplaceable : 1; unsigned int isDeferred : 1; unsigned int isFromStarExport : 1; unsigned int variableOrModuleOrExportOrField; };
struct AOTIndirectExport { unsigned int module; unsigned int importName; };
struct AOTSyntheticExport { unsigned int name : 24; unsigned int absentIsUndefined : 1; unsigned int hasVariable : 1; unsigned int isBoundByRequiredName : 1; unsigned int isReplaceable : 1; unsigned int unused : 4; AOTSlotData variable; };
struct AOTRequiredName { unsigned int exporter : 31; unsigned int mayBeAbsent : 1; unsigned int name; };
struct AOTExportStatement { unsigned int requiredName; unsigned int exportName : 31; unsigned int dropsExportIfAbsent : 1; unsigned int specifier : 31; unsigned int isOfStar : 1; };
struct AOTAmbiguousExport { unsigned int module; unsigned int name; };
struct AOTSourceStamp { unsigned int module; unsigned int low; unsigned int high; };
struct AOTModuleFailure { unsigned int importer; unsigned int specifier; unsigned int referrer; };
struct AOTNameOfStatement { unsigned int module; unsigned int name; };
struct AOTStarAsWritten { unsigned int module; unsigned int target; unsigned int place : 31; unsigned int isFollowed : 1; };
struct AOTWriterOfExport { unsigned int module; unsigned int place; unsigned int writer; };
struct AOTUncompiledModule { unsigned int module; unsigned int typeAttribute; };
struct AOTRequestedOriginal { unsigned int function; unsigned int specifier; };
struct AOTImportOfHeldFile { unsigned int file; unsigned int importer; };
struct AOTCompiledRuntimeModule { unsigned int registryID; unsigned int module : 30; unsigned int valueStaysWithCompiledCode : 1; unsigned int recordIsHandedOutFrozen : 1; };
struct AOTStateOfLibraryModule { unsigned int moduleAndKind; unsigned int first; unsigned int count; };
struct AOTCompiledRuntimeFunction { unsigned int id; unsigned int function; unsigned int visibility; };
struct AOTModuleStartStep { unsigned int operation : 4; unsigned int flag : 1; unsigned int operand : 27; };
