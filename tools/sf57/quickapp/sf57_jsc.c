/* SPDX-License-Identifier: Apache-2.0 */
/* Build a raw QuickApp module with the target's QuickJS sources. This only
 * compiles source, never executes the input or reads external bytecode.
 */
#include "quickjs.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#if defined(CONFIG_BIGNUM) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "SF57 QuickApp requires little-endian QuickJS without BIGNUM"
#endif

static int exception(JSContext *ctx, const char *filename)
{
    JSValue ex = JS_GetException(ctx);
    const char *message = JS_ToCString(ctx, ex);
    fprintf(stderr, "%s: %s\n", filename, message ? message : "QuickJS exception");
    JS_FreeCString(ctx, message);
    JS_FreeValue(ctx, ex);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s input.js output.jsc\n", argv[0]);
        return 2;
    }
    FILE *input = fopen(argv[1], "rb");
    if (!input || fseek(input, 0, SEEK_END)) {
        perror(argv[1]);
        return 1;
    }
    long len = ftell(input);
    if (len <= 0 || len > INT_MAX || fseek(input, 0, SEEK_SET)) {
        fprintf(stderr, "%s: invalid source length\n", argv[1]);
        return 1;
    }
    char *src = malloc((size_t)len + 1);
    if (!src || fread(src, 1, len, input) != (size_t)len || fclose(input)) {
        fprintf(stderr, "%s: cannot read source\n", argv[1]);
        return 1;
    }
    src[len] = 0;
    JSRuntime *rt = JS_NewRuntime();
    if (!rt) return 1;
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) return 1;
    JSValue module = JS_Eval(ctx, src, len, "app.js",
                             JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    free(src);
    if (JS_IsException(module)) return exception(ctx, argv[1]);
    size_t size;
    uint8_t *bc = JS_WriteObject(ctx, &size, module, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, module);
    if (!bc) return exception(ctx, argv[1]);
    if (!size || bc[0] != 1) {
        fprintf(stderr, "%s: unsupported QuickJS bytecode version\n", argv[1]);
        return 1;
    }
    JSRuntime *test_rt = JS_NewRuntime();
    if (!test_rt) return 1;
    JSContext *test = JS_NewContext(test_rt);
    if (!test) return 1;
    JSValue decoded = JS_ReadObject(test, bc, size, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(decoded)) return exception(test, argv[1]);
    if (JS_VALUE_GET_TAG(decoded) != JS_TAG_MODULE) {
        fprintf(stderr, "%s: invalid module\n", argv[1]);
        return 1;
    }
    JS_FreeValue(test, decoded);
    JS_FreeContext(test);
    JS_FreeRuntime(test_rt);
    FILE *output = fopen(argv[2], "wb");
    if (!output || fwrite(bc, 1, size, output) != size || fclose(output)) {
        perror(argv[2]);
        return 1;
    }
    js_free(ctx, bc);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return 0;
}
