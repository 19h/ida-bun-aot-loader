[← Reading a database](README.md) · [Comments](comments.md) · [Function tables](../specifications/bunaot/program-tables/functions.md)

# Names and folders

Every name states where it comes from by its prefix. Characters other than letters, digits, `_` and
`$` become `_`, and a name has at most 160 bytes.

## JavaScript functions

| Name | Function |
| --- | --- |
| `js_parse` | The function `parse` |
| `js_Point_length` | Method of a class |
| `js_get_size`, `js_Point_get_size` | Getter. Setters have `set_` |
| `js_module_flow_ts` | The body of a module |
| `js_config_default` | Default export of `config` |
| `js_Array_prototype_map` | Built-in function that is compiled into the image |
| `js_Array_prototype_map_cb` | Callback passed to that function |
| `js_guarded__f12` | Unnamed function in `guarded` |
| `js_flow__f7` | Unnamed function in the module `flow` |
| `js_m12__f340` | Unnamed function in a module without a path |
| `js_runtime__f88` | Unnamed function of Bun's runtime |
| `js_f900` | Nothing known but the number |
| `js_vcall_area` | Finds the method `area` for an object of any class |

The number is that of the [source function](../specifications/bunaot/functions.md#number-spaces). If two source
functions have the same name, both get `__f` and their number. So `js_parse` can become `js_parse__f311` in
another build of a program.

### Suffixes

A suffix states the [role](../specifications/bunaot/functions.md#roles) of a unit.

| Suffix | Unit |
| --- | --- |
| None | The body, for arguments of known types |
| `__entry` | Entry for calls with boxed arguments |
| `__new`, `__construct` | Entry for `new`. The second allocates `this` |
| `__async`, `__generator` | The part that suspends and resumes |
| `__start` | Starts a module |
| `__slow` | Body for arguments of unexpected types |
| `__guard` | Checks the types of arguments |
| `__virtual` | Entry through the method table |
| `__part` | Role not known |

Pieces of a unit add another suffix with an offset from its start.

| Suffix | Piece |
| --- | --- |
| `__catch_4c`, `__finally_219` | [Exception handler](README.md#exception-handlers) |
| `__handler_…` | Handler that can be either |
| `__inner`, `__inner_…` | A second entry, such as the start of a loop that calls itself |

### Which name wins

A function can have several candidates. The first in this order is used.

| Order | Source |
| ---: | --- |
| 1 | It is the body of a module |
| 2 | The image states a name |
| 3 | It implements a built-in |
| 4 | It is a member of a class |
| 5 | An object field always holds it |
| 6 | A module exports it |
| 7 | It is a constructor |
| 8 | Code stores it in a variable or field |
| 9 | Code puts it in an object under a constant key |
| 10 | Code passes it to a known function |
| 11 | It is inside a named function |
| 12 | Its number |

From 8 on, the name is an inference from code. It says how the program uses the function, which
need not be its name in the source.

## Stubs and operations

| Name | Code |
| --- | --- |
| `stub_GetById_…` | [Stub](../specifications/bunaot/machine/stubs.md) of the family `GetById` |
| `stub_CreateConstant_String_rcx` | With its form and operand register |
| `stub_…_n2`, `stub_…_i20` | With a count of 2, with the immediate 20 (decimal) |
| `rt_ThrowNotIterable` | Calls a runtime operation, `operationAOTThrowNotIterable` in the engine |
| `rt_…_by_jump`, `rt_…_keeping_registers` | How it is called |
| `rt_common_…` | Code that such stubs share |
| `builtin_console_log` | Returns a built-in object, here the function `console.log` |
| `stub_CallDirectFunction_WithHostFrame` | [Calls a native function](README.md#calls-of-native-functions) |
| `GetById_x`, `WriteBarrier_of_rbx` | Thunk with its constant or register |
| `throw_…`, `new_…`, `global_…` | Thunk that throws, allocates or loads a global |
| `via_…` | Stub without a known key, after the only operation that it calls |
| `…__copy1` | In a [copy of the shared code](../specifications/bunaot/code.md#copies-of-shared-code) |

A thunk that would have the name of another one ends with its code offset.

Names such as `native_console_log` and `JSInt_minus_200` are not addresses. They are members of
[enums](types.md#numbers-as-enums) and of [`JSValue`](types.md#values-and-cells).

## Regular expressions

| Name | Code |
| --- | --- |
| `re_12` | Record 12, for 8-bit strings |
| `re_12_16bit` | The same for 16-bit strings |
| `re_12_match` | Called by JavaScript code for this literal |
| `re_find_class_…` | [Shared routine](../specifications/bunaot/regexps.md#shared-routines) |
| `re_no_16bit_code` | Stands for missing code |

## Native calls and WebAssembly

| Name | Code |
| --- | --- |
| `ffi_invoke` | Calls a native function |
| `ffi_callback_3`, `ffi_callback_common` | Entry of a callback, and what all share |
| `wasm0_func17`, `wasm0_func17_trapping` | Function 17 of module 0, imports included |
| `wasm0_import2`, `wasm0_js_import2` | Import stubs |
| `wasm0_js_entry1` | Entry for calls from JavaScript |

## Data

| Name | Item |
| --- | --- |
| `aot_header`, `aot_Functions`, `aot_modulesByPath` | Header, section or program table |
| `strconst_4_walrus` | String constant 4 |
| `str_1b4d_bad_json` | String header, by hexadecimal `StringID` |
| `longstr_…`, `strhash_…` | Long string, hash of a string constant |
| `class_…`, `layout_17`, `type_3` | Records of [object tables](../specifications/bunaot/program-tables/objects.md) |
| `module_5`, `modulepath_…`, `moduledir_…` | Records of modules |
| `regexp_12`, `regexp_hash_…` | Records of regular expressions |
| `double_1_25`, `number_…`, `text_walrus` | Constants of the code |
| `strsw_…` | [String switch](../specifications/bunaot/code.md#string-switches) |

## Folders

The function list is sorted into folders.

| Folder | Content |
| --- | --- |
| `functions/<path>` | Functions of a source file |
| `functions/unknown module` | Functions of no known module |
| `functions/unnamed modules/#12` | Module without a path |
| `stubs`, `stubs/<Family>` | Stubs |
| `thunks`, `thunks/<Family>`, `thunks/runtime` | Thunks |
| `runtime` | Stubs that call a runtime operation |
| `regexp`, `regexp/match`, `regexp/shared` | Regular expressions |
| `ffi`, `wasm` | Native calls, WebAssembly |

The option [`no-folders`](../reference/loader-options.md#groups) leaves the list flat.
