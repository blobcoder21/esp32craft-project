# SIMD Test Infrastructure: Alternative Approaches Analysis

## Current Implementation Assessment

The current `simd_test.c` has these structural issues:

1. **Massive switch statement** in `run_test_case()` (116 lines) with manual per-test logic
2. **Fragile args array mapping** - `args[3]` means `dst_scalar` for vec4 but `len` for vec3
3. **Duplicated benchmark/compare logic** across 8 case blocks
4. **Coupled registration/execution** - adding a test requires changes in both `simd_test_run_all()` AND `run_test_case()`
4. **Implicit contracts** - no type safety on arg arrays, easy to misalign pointers

---

## Alternative Evaluation

### Alternative 1: Current Approach (Separate simd_args/scalar_args per case)

**Status:** Already implemented

| Aspect | Assessment |
|--------|------------|
| **Complexity** | High - 8 nearly-identical case blocks |
| **Maintainability** | Poor - adding test = modify 2 places + manual args wiring |
| **Bug Risk** | High - pointer misalignment bugs silent until runtime |
| **Code Duplication** | Severe - benchmark + compare logic repeated 8x |

**Verdict:** Technical debt. Works but painful to extend.

---

### Alternative 2: Benchmark Macros Accept Separate simd_dst/scalar_dst

**Concept:** Modify `RUN_BENCHMARK_*` macros to take explicit `simd_dst` and `scalar_dst` pointers.

```c
// Before: single args array, manual split in each case
#define RUN_BENCHMARK_VEC4(name, fn, args, iters) \
    fn((args)[0], (args)[1], (args)[2], (args)[3], (int)(args)[4])

// After: explicit dst pointers
#define RUN_BENCHMARK_VEC4(name, fn, a, b, dst_simd, dst_scalar, len, iters) do { \
    for (int i = 0; i < (iters); i++) { \
        fn(a, b, dst_simd, len); \          // SIMD writes to dst_simd \
        fn(a, b, dst_scalar, len); \        // scalar writes to dst_scalar \
    } \
} while(0)
```

**Trade-offs:**
| Aspect | Assessment |
|--------|------------|
| **Complexity** | Reduces per-case boilerplate slightly |
| **Maintainability** | Marginal improvement - still need per-case macro invocations |
| **Bug Risk** | Still manual arg wiring per test |
| **Code Duplication** | Reduces compare logic but not dispatch logic |

**Verdict:** Incremental improvement only. Doesn't solve core architectural issues.

---

### Alternative 3: Unified Test Runner Dispatching on test_type

**Concept:** Replace `switch(idx)` with `switch(tc->test_type)` using function pointers for per-type execution.

```c
typedef struct {
    int test_type;
    // Generic execute function per type
    void (*run_fn)(test_case_t *tc);
    void (*compare_fn)(test_case_t *tc);
} test_type_dispatch_t;

static const test_type_dispatch_t dispatch_table[] = {
    [0] = { .run_fn = run_vec4_test, .compare_fn = compare_vec4 },
    [1] = { .run_fn = run_vec3_test, .compare_fn = compare_vec3 },
    [2] = { .run_fn = run_blend_test, .compare_fn = compare_blend },
    [3] = { .run_fn = run_edge_test, .compare_fn = compare_edge },
    [4] = { .run_fn = run_mem_test, .compare_fn = compare_mem },
};
```

**Trade-offs:**
| Aspect | Assessment |
|--------|------------|
| **Complexity** | Moderate - adds dispatch table but removes giant switch |
| **Maintainability** | Better - new test types add to table, not switch |
| **Bug Risk** | Medium - still manual per-type runners |
| **Code Duplication** | Reduced - common loop in `run_test_case()` |

**Verdict:** Solid middle ground. Improves structure but per-type runners still needed.

---

### Alternative 4: Complete Separation - Registration ↔ Execution

**Concept:** Test registration declares **what** to test (metadata), execution engine handles **how** (generic wiring).

```c
// Registration: declarative metadata only
typedef struct {
    const char *name;
    // Function pointers with CORRECT signatures (no void* casts)
    int (*simd_fn)(void);
    int (*scalar_fn)(void);
    // Buffer requirements (not pointers!)
    struct {
        size_t num_inputs;
        size_t input_sizes[4];
        size_t output_size;
        size_t elem_size;
    } buffers;
    int iterations;
} test_metadata_t;

// Execution: generic engine
static void run_test_generic(const test_metadata_t *tm, void **buffers) {
    // 1. Wire inputs from buffers[] based on tm->buffers.num_inputs
    // 2. Allocate/assign output buffers (simd_dst, scalar_dst)
    // 3. Run benchmarks using tm->simd_fn, tm->scalar_fn with correct signatures
    // 4. Compare using tm->buffers.output_size, tm->buffers.elem_size
    // 5. Log results
}
```

**Trade-offs:**
| Aspect | Assessment |
|--------|------------|
| **Complexity** | Higher initial design effort |
| **Maintainability** | **Best** - add test = one struct literal, zero execution code |
| **Bug Risk** | **Lowest** - no manual pointer wiring, type-safe signatures |
| **Code Duplication** | **Eliminated** - single generic runner |
| **Extensibility** | **Best** - new test types = new metadata fields + runner logic once |

---

## Recommendation: **Alternative 4 (Complete Separation)**

### Why This Wins

1. **Eliminates the fragile `void*` args array** - each test declares exact signatures
2. **Single generic runner** - no switch, no per-case boilerplate
3. **Type safety** - function pointers match actual signatures, compiler catches mismatches
4. **Adding tests = 1 struct literal** - no touching execution code
5. **Benchmarks/comparison centralized** - fix once, applies everywhere

### Concrete Code Structure

```c
// ===== TYPE-SAFE FUNCTION SIGNATURES =====
// Each test type gets its own signature - no void* casting
typedef int (*vec4_fn_t)(short*, short*, int*, int);
typedef int (*vec4_u_fn_t)(uint16_t*, uint16_t*, uint16_t*, int);
typedef int (*vec3_fn_t)(short*, short*, int);
typedef int (*vec3_u_fn_t)(uint16_t*, uint16_t*, int);
typedef int (*blend_fn_t)(uint16_t*, uint16_t*, uint16_t*, int, uint8_t);
typedef int (*edge_fn_t)(float*, float*, float*, float*, float*, int16_t*, int);
typedef int (*mem_fn_t)(void*, void*, int);

// ===== TEST METADATA (Registration) =====
typedef enum {
    TEST_TYPE_VEC4,
    TEST_TYPE_VEC4_U,
    TEST_TYPE_VEC3,
    TEST_TYPE_VEC3_U,
    TEST_TYPE_BLEND,
    TEST_TYPE_BLEND_MAC,
    TEST_TYPE_EDGE,
    TEST_TYPE_MEM,
} test_type_e;

typedef struct {
    const char *name;
    test_type_e type;
    // Union of function pointers - only relevant one used per type
    union {
        vec4_fn_t       vec4;
        vec4_u_fn_t     vec4_u;
        vec3_fn_t       vec3;
        vec3_u_fn_t     vec3_u;
        blend_fn_t      blend;
        blend_fn_t      blend_mac;
        edge_fn_t       edge;
        mem_fn_t        mem;
    } simd_fn;
    union {
        vec4_fn_t       vec4;
        vec4_u_fn_t     vec4_u;
        vec3_fn_t       vec3;
        vec3_u_fn_t     vec3_u;
        blend_fn_t      blend;
        blend_fn_t      blend_mac;
        edge_fn_t       edge;
        mem_fn_t        mem;
    } scalar_fn;
    // Buffer spec (sizes, not pointers - pointers assigned at runtime)
    size_t input_count;
    size_t input_sizes[4];  // bytes per input
    size_t output_size;     // bytes for output buffer
    size_t elem_size;       // bytes per element (for compare)
    int iterations;
} test_metadata_t;

// ===== GENERIC RUNNER (Execution) =====
static void run_test_generic(const test_metadata_t *tm, void **buffers) {
    // buffers[0..input_count-1] = inputs
    // buffers[input_count] = simd_output
    // buffers[input_count+1] = scalar_output
    
    void *simd_out = buffers[tm->input_count];
    void *scalar_out = buffers[tm->input_count + 1];
    
    // Dispatch to type-specific benchmark (could be macro or function)
    switch (tm->type) {
        case TEST_TYPE_VEC4: {
            vec4_fn_t simd = (vec4_fn_t)tm->simd_fn.vec4;
            vec4_fn_t scalar = (vec4_fn_t)tm->scalar_fn.vec4;
            short *a = buffers[0], *b = buffers[1];
            int len = tm->output_size / sizeof(int);
            RUN_BENCHMARK_VEC4_GENERIC(tm->name, simd, scalar, a, b, simd_out, scalar_out, len, tm->iterations);
            break;
        }
        // ... other types similar
    }
    
    // Single compare call
    compare_results(simd_out, scalar_out, tm->output_size / tm->elem_size, tm->elem_size, tm->name);
}

// ===== REGISTRATION (simd_test_run_all) =====
static const test_metadata_t test_registry[] = {
    {
        .name = "MUL16S Vector Multiply",
        .type = TEST_TYPE_VEC4,
        .simd_fn.vec4 = test_mul16s_vector,
        .scalar_fn.vec4 = scalar_mul16s,
        .input_count = 2,
        .input_sizes = { TEST_SIZE * sizeof(short), TEST_SIZE * sizeof(short) },
        .output_size = TEST_SIZE * sizeof(int),
        .elem_size = sizeof(int),
        .iterations = TEST_ITERATIONS,
    },
    {
        .name = "MUL16U Vector Multiply",
        .type = TEST_TYPE_VEC4_U,
        .simd_fn.vec4_u = test_mul16u_scalar,
        .scalar_fn.vec4_u = scalar_mul16u,
        .input_count = 2,
        .input_sizes = { TEST_SIZE * sizeof(uint16_t), TEST_SIZE * sizeof(uint16_t) },
        .output_size = TEST_SIZE * sizeof(uint16_t),
        .elem_size = sizeof(uint16_t),
        .iterations = TEST_ITERATIONS,
    },
    // ... all tests as struct literals
};

// ===== EXECUTION LOOP =====
void simd_test_run_all(void) {
    // 1. Allocate ALL buffers upfront (already done in init_test_buffers)
    // 2. For each test, build buffers[] array pointing to the right globals
    // 3. Call run_test_generic()
    
    for (int i = 0; i < ARRAY_SIZE(test_registry); i++) {
        const test_metadata_t *tm = &test_registry[i];
        void *buffers[8];  // max inputs + 2 outputs
        
        // Wire buffers based on test type (could be automated with offset table)
        wire_buffers_for_test(tm, buffers);
        
        run_test_generic(tm, buffers);
    }
}
```

### Migration Path (Low Risk)

1. **Phase 1:** Add `test_metadata_t` struct and `run_test_generic()` alongside existing code
2. **Phase 2:** Migrate one test type (e.g., vec4) to new system, verify
3. **Phase 3:** Migrate remaining types incrementally
4. **Phase 4:** Remove old `test_case_t`, `run_test_case()`, `add_test_*()` functions
5. **Phase 5:** Clean up wrapper functions (`call_simd_vec4`, etc.) - direct calls now type-safe

### Key Benefits Realized

| Before | After |
|--------|-------|
| 8 `add_test_*()` functions | 0 - single struct array |
| 116-line `run_test_case()` switch | ~30-line generic runner + small type dispatch |
| Manual `simd_args`/`scalar_args` per case | Auto-wired from metadata |
| `void*` casts everywhere | Type-safe function pointers |
| Add test = 2+ code locations | Add test = 1 struct literal |
| Silent pointer bugs at runtime | Compiler catches signature mismatches |

---

## Implementation Priority

If doing incremental migration:

1. **First:** Define `test_metadata_t` and `run_test_generic()` 
2. **Second:** Create `RUN_BENCHMARK_*_GENERIC` macros that take explicit `simd_out`/`scalar_out`
3. **Third:** Migrate `TEST_TYPE_VEC4` and `TEST_TYPE_VEC4_U` (simplest, most similar)
4. **Fourth:** Migrate remaining types
5. **Fifth:** Delete legacy code

This approach reduces total LoC by ~40%, eliminates a major source of bugs, and makes the test suite trivial to extend.