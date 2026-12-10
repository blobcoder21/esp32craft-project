# SIMD Test Infrastructure: Alternative Approaches Analysis

## Current Implementation Overview

The current `run_test_case()` function uses a large `switch` statement with 8 cases (indices 0-7), each manually constructing `simd_args` and `scalar_args` arrays from the generic `tc->args[]`. This leads to:

- **Code duplication**: Each case manually maps arguments (lines 644-755)
- **Error-prone**: Easy to mismatch indices between simd/scalar arg arrays
- **Hard to extend**: Adding new test types requires modifying both registration AND execution
- **Inconsistent patterns**: Some cases use return values, others use output buffers

---

## Alternative 1: Modify Benchmark Macros to Accept Separate simd_dst/scalar_dst

### Concept
Change macros like `RUN_BENCHMARK_VEC4` to take separate destination pointers, eliminating the need for per-case arg array construction.

### Trade-offs

| Aspect | Assessment |
|--------|------------|
| **Complexity** | Low - macro change only |
| **Maintainability** | Improves slightly - less per-case boilerplate |
| **Bug Risk** | Low - minimal code change |
| **Code Duplication** | Reduces arg array construction, but switch statement remains |
| **Flexibility** | Limited - still need switch for different function signatures |

### Example Change
```c
#define RUN_BENCHMARK_VEC4(name, simd_fn, scalar_fn, args, simd_dst, scalar_dst, len, iterations) do { \
    uint64_t start = esp_timer_get_time(); \
    for (int i = 0; i < (iterations); i++) { \
        simd_fn((args)[0], (args)[1], simd_dst, (int)(args)[4]); \
    } \
    uint64_t end = esp_timer_get_time(); \
    double us_simd = (end - start) / (double)(iterations); \
    \
    start = esp_timer_get_time(); \
    for (int i = 0; i < (iterations); i++) { \
        scalar_fn((args)[0], (args)[1], scalar_dst, (int)(args)[4]); \
    } \
    end = esp_timer_get_time(); \
    double us_scalar = (end - start) / (double)(iterations); \
    \
    ESP_LOGI(TAG, "%s: SIMD=%.2f us/iter SCALAR=%.2f us/iter ratio=%.2fx", \
             (name), us_simd, us_scalar, us_simd/us_scalar); \
    compare_results(simd_dst, scalar_dst, (len), 4, (name)); \
} while(0)
```

**Verdict**: Incremental improvement only. Doesn't solve the fundamental dispatch problem.

---

## Alternative 2: Unified Test Runner Dispatching on test_type

### Concept
Replace the `switch(idx)` with a `switch(tc->test_type)` that handles all tests of the same type uniformly.

### Trade-offs

| Aspect | Assessment |
|--------|------------|
| **Complexity** | Medium - requires restructuring arg layout |
| **Maintainability** | High - single execution path per test type |
| **Bug Risk** | Medium - need to unify argument conventions |
| **Code Duplication** | Eliminates per-case duplication |
| **Extensibility** | Good - new tests just register, no execution changes |

### Key Challenge
Current `test_case_t` has different function pointer fields per type (`simd_fn_vec4`, `simd_fn_vec3`, etc.). A unified runner needs a common calling convention.

### Example Structure
```c
typedef struct {
    const char *name;
    int test_type;  // 0=vec4, 1=vec3, 2=blend, 3=edge, 4=mem
    
    // Unified function pointers - use void* for all args
    int (*simd_fn)(void** args);
    int (*scalar_fn)(void** args);
    
    // Argument descriptor tells runner how to interpret args[]
    struct {
        int num_inputs;
        int num_outputs;
        int output_indices[2];  // [0]=simd_dst_idx, [1]=scalar_dst_idx
        int elem_size;
    } arg_desc;
    
    void *args[8];
    int iterations;
} test_case_t;

static void run_test_case(int idx) {
    test_case_t *tc = &tests[idx];
    ESP_LOGI(TAG, "=== Test %d: %s ===", idx + 1, tc->name);
    
    // Single dispatch based on test_type
    switch (tc->test_type) {
        case 0: run_vec4_test(tc); break;
        case 1: run_vec3_test(tc); break;
        case 2: run_blend_test(tc); break;
        case 3: run_edge_test(tc); break;
        case 4: run_mem_test(tc); break;
    }
}

static void run_vec4_test(test_case_t *tc) {
    // args layout: [in1, in2, simd_out, scalar_out, len]
    void *in1 = tc->args[0];
    void *in2 = tc->args[1];
    void *simd_out = tc->args[2];
    void *scalar_out = tc->args[3];
    int len = (int)tc->args[4];
    
    RUN_BENCHMARK_VEC4_UNIFIED(tc->name, tc->simd_fn, tc->scalar_fn,
                               in1, in2, simd_out, scalar_out, len, tc->iterations);
}
```

**Verdict**: Good balance. Requires refactoring function signatures but centralizes logic.

---

## Alternative 3: Separate Test Registration from Execution Completely

### Concept
Use a table-driven approach where tests are defined as data structures, and a generic runner executes them. Similar to parameterized testing frameworks.

### Trade-offs

| Aspect | Assessment |
|--------|------------|
| **Complexity** | Highest - requires significant refactor |
| **Maintainability** | Highest - tests are pure data |
| **Bug Risk** | Highest during transition, lowest long-term |
| **Code Duplication** | Near zero |
| **Extensibility** | Excellent - new tests = new data entries |
| **Debuggability** | Harder - execution is generic |

### Example Structure
```c
// Test metadata only - no function pointers in test_case_t
typedef struct {
    const char *name;
    int test_type;
    void *args[8];
    int iterations;
} test_case_t;

// Separate execution table - maps test_type to runner
typedef struct {
    int test_type;
    void (*runner)(const test_case_t *tc);
} test_runner_entry_t;

static const test_runner_entry_t runners[] = {
    {0, run_vec4_test},
    {1, run_vec3_test},
    {2, run_blend_test},
    {3, run_edge_test},
    {4, run_mem_test},
};

void simd_test_run_all(void) {
    // Register tests as pure data
    static const test_case_t test_definitions[] = {
        {"MUL16S Vector Multiply", 0, {g_a, g_b, g_dst_i, g_dst_i_scalar, (void*)TEST_SIZE}, TEST_ITERATIONS},
        {"MUL16U Vector Multiply", 0, {g_a_u, g_b_u, g_dst_u, g_dst_u_scalar, (void*)TEST_SIZE}, TEST_ITERATIONS},
        {"MAC16 Accumulator (signed)", 1, {g_a, g_b, NULL, (void*)TEST_SIZE}, TEST_ITERATIONS},
        // ... etc
    };
    
    for (int i = 0; i < ARRAY_SIZE(test_definitions); i++) {
        tests[i] = test_definitions[i];
    }
    num_tests = ARRAY_SIZE(test_definitions);
    
    // Execute using runner table
    for (int i = 0; i < num_tests; i++) {
        for (int r = 0; r < ARRAY_SIZE(runners); r++) {
            if (runners[r].test_type == tests[i].test_type) {
                runners[r].runner(&tests[i]);
                break;
            }
        }
    }
}
```

**Verdict**: Best for long-term maintainability but highest upfront cost. Over-engineered for ~8 tests.

---

## Recommendation: **Alternative 2 (Unified Test Runner)** — Best Balance

### Rationale
1. **Pragmatic scope**: 8 test cases don't justify full data-driven framework (Alt 3)
2. **Addresses root cause**: Eliminates the per-case `switch` and arg array construction
3. **Manageable risk**: Can be done incrementally - one test_type at a time
4. **Preserves debuggability**: Each test_type has a named runner function
5. **Future-proof**: Easy to add test_type 5, 6, etc. without touching runner logic

### Concrete Implementation Plan

#### Step 1: Refactor `test_case_t` to use unified function pointers
```c
typedef struct {
    const char *name;
    int test_type;
    
    // Unified: all functions take (void** args, int arg_count)
    int (*simd_fn)(void** args, int arg_count);
    int (*scalar_fn)(void** args, int arg_count);
    
    // Argument descriptor for the runner
    struct {
        int num_inputs;
        int simd_out_idx;
        int scalar_out_idx;
        int len_idx;
        int elem_size;
        int extra_args[4];  // For blend: alpha_idx, etc.
    } layout;
    
    void *args[8];
    int iterations;
} test_case_t;
```

#### Step 2: Create runner functions per test_type
```c
static void run_vec4_test(const test_case_t *tc) {
    // Layout: [in1, in2, simd_out, scalar_out, len]
    void *in1 = tc->args[0];
    void *in2 = tc->args[1];
    void *simd_out = tc->args[tc->layout.simd_out_idx];
    void *scalar_out = tc->args[tc->layout.scalar_out_idx];
    int len = (int)tc->args[tc->layout.len_idx];
    
    // Run benchmarks
    RUN_BENCHMARK_VEC4(tc->name, tc->simd_fn, tc->scalar_fn,
                       in1, in2, simd_out, scalar_out, len, tc->iterations);
}

static void run_vec3_test(const test_case_t *tc) {
    // Layout: [in1, in2, unused, len] - return value compared
    int simd_result = tc->simd_fn(tc->args, 4);
    int scalar_result = tc->scalar_fn(tc->args, 4);
    // Compare and log
}

static void run_blend_test(const test_case_t *tc) {
    // Layout: [fg, bg, simd_out, len, alpha, scalar_out]
    uint8_t alpha = (uint8_t)(uintptr_t)tc->args[tc->layout.extra_args[0]];
    // ...
}
```

#### Step 3: Single dispatch in `run_test_case`
```c
static void run_test_case(int idx) {
    test_case_t *tc = &tests[idx];
    ESP_LOGI(TAG, "=== Test %d: %s ===", idx + 1, tc->name);
    
    static void (*runners[5])(const test_case_t*) = {
        run_vec4_test, run_vec3_test, run_blend_test, run_edge_test, run_mem_test
    };
    
    if (tc->test_type >= 0 && tc->test_type < 5) {
        runners[tc->test_type](tc);
    }
}
```

#### Step 4: Update registration to populate layout
```c
static void add_test_vec4(const char *name, int (*simd_fn)(void**,int), int (*scalar_fn)(void**,int),
                          void **args, int iterations) {
    tests[num_tests] = (test_case_t){
        .name = name,
        .test_type = 0,
        .simd_fn = simd_fn,
        .scalar_fn = scalar_fn,
        .layout = {.num_inputs=2, .simd_out_idx=2, .scalar_out_idx=3, .len_idx=4, .elem_size=4},
        .iterations = iterations
    };
    memcpy(tests[num_tests].args, args, 5 * sizeof(void*));
    num_tests++;
}
```

### Migration Strategy (Low Risk)
1. **Phase 1**: Add `layout` field and runner functions alongside existing code
2. **Phase 2**: Migrate one test_type at a time (start with vec4 - simplest)
3. **Phase 3**: Remove old `switch(idx)` cases as they're migrated
4. **Phase 4**: Delete old per-type function pointer fields

### Expected Outcomes
- **Lines of code**: ~150 lines removed from `run_test_case` switch
- **Bug surface**: Arg index mismatches eliminated (single layout per type)
- **New test addition**: ~5 lines (registration only, no execution code)
- **Build verification**: All existing tests continue to pass at each phase

---

## Alternative Worth Considering: Macro-Based Test Registration

If you want even less boilerplate, combine Alt 2 with a registration macro:

```c
#define REGISTER_VEC4_TEST(name, simd_fn, scalar_fn, a, b, simd_out, scalar_out, len, iters) \
    do { \
        void *args[5] = {(a), (b), (simd_out), (scalar_out), (void*)(len)}; \
        test_case_t tc = { \
            .name = (name), .test_type = 0, \
            .simd_fn = (int(*)(void**,int))(simd_fn), \
            .scalar_fn = (int(*)(void**,int))(scalar_fn), \
            .layout = {.simd_out_idx=2, .scalar_out_idx=3, .len_idx=4, .elem_size=4}, \
            .iterations = (iters) \
        }; \
        memcpy(tc.args, args, sizeof(args)); \
        tests[num_tests++] = tc; \
    } while(0)

// Usage:
REGISTER_VEC4_TEST("MUL16S Vector Multiply", call_simd_vec4, call_scalar_vec4,
                   g_a, g_b, g_dst_i, g_dst_i_scalar, TEST_SIZE, TEST_ITERATIONS);
```

This eliminates the `add_test_*` functions entirely.

---

## Summary

| Approach | Effort | Risk | Maintainability | Best For |
|----------|--------|------|-----------------|----------|
| Current | - | - | Poor | - |
| Alt 1: Macro dst pointers | Low | Low | Marginal | Quick win only |
| **Alt 2: Unified runner** | **Medium** | **Low-Med** | **Excellent** | **Recommended** |
| Alt 3: Data-driven | High | High | Maximum | Large test suites (50+) |

**Start with Alternative 2**. It solves the core duplication problem with manageable refactoring scope and provides a clean extension path for future SIMD instructions (e.g., FP16, BF16, tensor ops).