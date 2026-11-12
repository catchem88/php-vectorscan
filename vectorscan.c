#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "php.h"
#include "php_ini.h"
#include "ext/standard/info.h"
#include "ext/spl/spl_exceptions.h"
#include "zend_exceptions.h"
#include "php_vectorscan.h"

#include <hs/hs.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    hs_database_t *db;
    zend_long mode;
    uint32_t pattern_count;
    zend_object std;
} vs_db_object;

typedef struct {
    hs_scratch_t *scratch;
    zend_object *db_obj;
    zend_object std;
} vs_scanner_object;

typedef struct {
    hs_stream_t *stream;
    hs_scratch_t *scratch;
    zend_object *db_obj;
    bool closed;
    zend_object std;
} vs_stream_object;

typedef struct {
    zval matches;
    bool has_callback;
    bool halt;
    bool collect;
    zend_ulong count;
    zend_fcall_info fci;
    zend_fcall_info_cache fcc;
    zval params[3];
} vs_match_ctx;

static zend_class_entry *vs_db_ce;
static zend_class_entry *vs_scanner_ce;
static zend_class_entry *vs_stream_ce;

static zend_object_handlers vs_db_handlers;
static zend_object_handlers vs_scanner_handlers;
static zend_object_handlers vs_stream_handlers;

static inline vs_db_object *vs_db_from_obj(zend_object *obj) {
    return (vs_db_object *)((char *)obj - XtOffsetOf(vs_db_object, std));
}

static inline vs_scanner_object *vs_scanner_from_obj(zend_object *obj) {
    return (vs_scanner_object *)((char *)obj - XtOffsetOf(vs_scanner_object, std));
}

static inline vs_stream_object *vs_stream_from_obj(zend_object *obj) {
    return (vs_stream_object *)((char *)obj - XtOffsetOf(vs_stream_object, std));
}

#define Z_VS_DB_P(zv) vs_db_from_obj(Z_OBJ_P(zv))
#define Z_VS_SCANNER_P(zv) vs_scanner_from_obj(Z_OBJ_P(zv))
#define Z_VS_STREAM_P(zv) vs_stream_from_obj(Z_OBJ_P(zv))

static zend_object *vs_db_create_object(zend_class_entry *ce) {
    vs_db_object *intern = zend_object_alloc(sizeof(vs_db_object), ce);
    zend_object_std_init(&intern->std, ce);
    object_properties_init(&intern->std, ce);
    intern->std.handlers = &vs_db_handlers;
    return &intern->std;
}

static void vs_db_free_obj(zend_object *object) {
    vs_db_object *intern = vs_db_from_obj(object);
    if(intern->db != NULL) {
        hs_free_database(intern->db);
        intern->db = NULL;
    }
    zend_object_std_dtor(object);
}

static zend_object *vs_scanner_create_object(zend_class_entry *ce) {
    vs_scanner_object *intern = zend_object_alloc(sizeof(vs_scanner_object), ce);
    zend_object_std_init(&intern->std, ce);
    object_properties_init(&intern->std, ce);
    intern->std.handlers = &vs_scanner_handlers;
    return &intern->std;
}

static void vs_scanner_free_obj(zend_object *object) {
    vs_scanner_object *intern = vs_scanner_from_obj(object);
    if(intern->scratch != NULL) {
        hs_free_scratch(intern->scratch);
        intern->scratch = NULL;
    }
    if(intern->db_obj != NULL) {
        OBJ_RELEASE(intern->db_obj);
        intern->db_obj = NULL;
    }
    zend_object_std_dtor(object);
}

static zend_object *vs_stream_create_object(zend_class_entry *ce) {
    vs_stream_object *intern = zend_object_alloc(sizeof(vs_stream_object), ce);
    zend_object_std_init(&intern->std, ce);
    object_properties_init(&intern->std, ce);
    intern->std.handlers = &vs_stream_handlers;
    return &intern->std;
}

static void vs_stream_free_obj(zend_object *object) {
    vs_stream_object *intern = vs_stream_from_obj(object);
    if(intern->stream != NULL) {
        hs_close_stream(intern->stream, intern->scratch, NULL, NULL);
        intern->stream = NULL;
    }
    if(intern->scratch != NULL) {
        hs_free_scratch(intern->scratch);
        intern->scratch = NULL;
    }
    if(intern->db_obj != NULL) {
        OBJ_RELEASE(intern->db_obj);
        intern->db_obj = NULL;
    }
    zend_object_std_dtor(object);
}

static const char *vs_error_string(hs_error_t err) {
    switch(err) {
        case HS_INVALID:
            return "Invalid parameter";
        case HS_NOMEM:
            return "Insufficient memory";
        case HS_SCAN_TERMINATED:
            return "Scan terminated by callback";
        case HS_COMPILER_ERROR:
            return "Compiler error";
        case HS_DB_VERSION_ERROR:
            return "Database version error";
        case HS_DB_PLATFORM_ERROR:
            return "Database platform error";
        case HS_DB_MODE_ERROR:
            return "Database mode error";
        case HS_BAD_ALIGN:
            return "Bad alignment";
        case HS_BAD_ALLOC:
            return "Bad allocation";
        case HS_SCRATCH_IN_USE:
            return "Scratch in use";
        case HS_ARCH_ERROR:
            return "Unsupported architecture";
        case HS_INSUFFICIENT_SPACE:
            return "Insufficient space";
        case HS_UNKNOWN_ERROR:
            return "Unknown error";
        default:
            return "Unexpected vectorscan error";
    }
}

static bool vs_setup_callback(zval *callback, vs_match_ctx *ctx) {
    ctx->has_callback = 0;
    if(callback != NULL && Z_TYPE_P(callback) != IS_NULL) {
        if(zend_fcall_info_init(callback, 0, &ctx->fci, &ctx->fcc, NULL, NULL) != SUCCESS) {
            return 0;
        }
        ctx->has_callback = 1;
    }
    return 1;
}

static int vs_on_match(unsigned int id, unsigned long long from, unsigned long long to,
                       unsigned int flags, void *context) {
    vs_match_ctx *ctx = (vs_match_ctx *)context;
    zval match;

    (void)flags;

    ctx->count++;

    if(ctx->collect) {
        array_init(&match);
        add_assoc_long(&match, "id", (zend_long)id);
        add_assoc_long(&match, "from", (zend_long)from);
        add_assoc_long(&match, "to", (zend_long)to);
        add_next_index_zval(&ctx->matches, &match);
    }

    if(ctx->has_callback) {
        zval retval;
        ZVAL_UNDEF(&retval);
        ZVAL_LONG(&ctx->params[0], (zend_long)id);
        ZVAL_LONG(&ctx->params[1], (zend_long)from);
        ZVAL_LONG(&ctx->params[2], (zend_long)to);

        ctx->fci.retval = &retval;
        ctx->fci.params = ctx->params;
        ctx->fci.param_count = 3;
        ctx->fci.named_params = NULL;

        if(zend_call_function(&ctx->fci, &ctx->fcc) == SUCCESS) {
            if(Z_TYPE(retval) == IS_FALSE) {
                ctx->halt = 1;
            }
            zval_ptr_dtor(&retval);
        }

        if(EG(exception)) {
            return 1;
        }
    }

    return ctx->halt ? 1 : 0;
}

static void vs_throw_hs_error(hs_error_t err, const char *what) {
    zend_throw_exception_ex(spl_ce_RuntimeException, (zend_long)err, "%s: %s", what,
                            vs_error_string(err));
}

static hs_database_t *vs_compile(zval *patterns, zval *flags, zval *ids, zend_long mode,
                                 uint32_t *pattern_count) {
    uint32_t count = zend_hash_num_elements(Z_ARRVAL_P(patterns));
    uint32_t flag_count = flags != NULL ? zend_hash_num_elements(Z_ARRVAL_P(flags)) : 0;
    uint32_t id_count = ids != NULL ? zend_hash_num_elements(Z_ARRVAL_P(ids)) : 0;
    const char **expressions;
    unsigned int *cflags;
    unsigned int *cids;
    zval *entry;
    uint32_t i = 0;
    hs_database_t *db = NULL;
    hs_compile_error_t *compile_error = NULL;
    hs_error_t err;

    if(count == 0) {
        zend_argument_value_error(1, "must contain at least one pattern");
        return NULL;
    }
    if(flag_count != 0 && flag_count != count) {
        zend_argument_value_error(2, "must be empty or contain exactly %u elements", count);
        return NULL;
    }
    if(id_count != 0 && id_count != count) {
        zend_argument_value_error(3, "must be empty or contain exactly %u elements", count);
        return NULL;
    }
    if(mode != HS_MODE_BLOCK && mode != HS_MODE_STREAM && mode != HS_MODE_VECTORED) {
        zend_argument_value_error(4, "must be MODE_BLOCK, MODE_STREAM or MODE_VECTORED");
        return NULL;
    }

    expressions = safe_emalloc(count, sizeof(char *), 0);
    cflags = safe_emalloc(count, sizeof(unsigned int), 0);
    cids = safe_emalloc(count, sizeof(unsigned int), 0);

    ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(patterns), entry) {
        zend_string *str;
        ZVAL_DEREF(entry);
        if(Z_TYPE_P(entry) != IS_STRING) {
            efree(expressions);
            efree(cflags);
            efree(cids);
            zend_argument_value_error(1, "must contain only strings");
            return NULL;
        }
        str = Z_STR_P(entry);
        if(memchr(ZSTR_VAL(str), '\0', ZSTR_LEN(str)) != NULL) {
            efree(expressions);
            efree(cflags);
            efree(cids);
            zend_argument_value_error(1, "pattern at index %u contains a NUL byte", i);
            return NULL;
        }
        expressions[i] = ZSTR_VAL(str);
        cflags[i] = 0;
        cids[i] = i;
        i++;
    } ZEND_HASH_FOREACH_END();

    if(flag_count != 0) {
        i = 0;
        ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(flags), entry) {
            zval *value = entry;
            ZVAL_DEREF(value);
            if(Z_TYPE_P(value) != IS_LONG) {
                efree(expressions);
                efree(cflags);
                efree(cids);
                zend_argument_value_error(2, "must contain only integers");
                return NULL;
            }
            cflags[i++] = (unsigned int)Z_LVAL_P(value);
        } ZEND_HASH_FOREACH_END();
    }

    if(id_count != 0) {
        i = 0;
        ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(ids), entry) {
            zval *value = entry;
            ZVAL_DEREF(value);
            if(Z_TYPE_P(value) != IS_LONG) {
                efree(expressions);
                efree(cflags);
                efree(cids);
                zend_argument_value_error(3, "must contain only integers");
                return NULL;
            }
            cids[i++] = (unsigned int)Z_LVAL_P(value);
        } ZEND_HASH_FOREACH_END();
    }

    err = hs_compile_multi(expressions, cflags, cids, count, (unsigned int)mode, NULL, &db,
                           &compile_error);

    efree(expressions);
    efree(cflags);
    efree(cids);

    if(err != HS_SUCCESS) {
        int expression = compile_error != NULL ? compile_error->expression : -1;
        char *message = compile_error != NULL && compile_error->message != NULL
                            ? estrdup(compile_error->message)
                            : estrdup("failed to compile patterns");

        if(compile_error != NULL) {
            hs_free_compile_error(compile_error);
        }

        if(expression >= 0) {
            zend_throw_exception_ex(spl_ce_RuntimeException, (zend_long)err,
                                    "Vectorscan compile error in pattern %d: %s", expression,
                                    message);
        } else {
            zend_throw_exception_ex(spl_ce_RuntimeException, (zend_long)err,
                                    "Vectorscan compile error: %s", message);
        }
        efree(message);
        return NULL;
    }

    *pattern_count = count;
    return db;
}

ZEND_BEGIN_ARG_INFO_EX(arginfo_vs_version, 0, 0, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_INFO_EX(arginfo_vs_db_construct, 0, 0, 1)
    ZEND_ARG_TYPE_INFO(0, patterns, IS_ARRAY, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, flags, IS_ARRAY, 0, "[]")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, ids, IS_ARRAY, 0, "[]")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, mode, IS_LONG, 0, "1")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_vs_db_size, 0, 0, IS_LONG, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_vs_db_info, 0, 0, IS_STRING, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_vs_db_serialize, 0, 0, IS_STRING, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_OBJ_INFO_EX(arginfo_vs_db_deserialize, 0, 2, VectorScan\\Database, 0)
    ZEND_ARG_TYPE_INFO(0, data, IS_STRING, 0)
    ZEND_ARG_TYPE_INFO(0, mode, IS_LONG, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_INFO_EX(arginfo_vs_scanner_construct, 0, 0, 1)
    ZEND_ARG_OBJ_INFO(0, database, VectorScan\\Database, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_vs_scan, 0, 1, IS_ARRAY, 0)
    ZEND_ARG_TYPE_INFO(0, data, IS_STRING, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, callback, IS_CALLABLE, 1, "null")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_vs_scan_count, 0, 1, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO(0, data, IS_STRING, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_vs_scan_vector, 0, 1, IS_ARRAY, 0)
    ZEND_ARG_TYPE_INFO(0, chunks, IS_ARRAY, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, callback, IS_CALLABLE, 1, "null")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_INFO_EX(arginfo_vs_stream_construct, 0, 0, 1)
    ZEND_ARG_OBJ_INFO(0, database, VectorScan\\Database, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_vs_stream_control, 0, 0, IS_ARRAY, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, callback, IS_CALLABLE, 1, "null")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_vs_stream_is_closed, 0, 0, _IS_BOOL, 0)
ZEND_END_ARG_INFO()

PHP_FUNCTION(vectorscan_version) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_STRING(hs_version());
}

PHP_FUNCTION(vectorscan_valid_platform) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_BOOL(hs_valid_platform() == HS_SUCCESS);
}

PHP_METHOD(VectorScan_Database, __construct) {
    zval *patterns;
    zval *flags = NULL;
    zval *ids = NULL;
    zend_long mode = HS_MODE_BLOCK;
    uint32_t pattern_count = 0;
    hs_database_t *db;
    vs_db_object *intern;

    ZEND_PARSE_PARAMETERS_START(1, 4)
        Z_PARAM_ARRAY(patterns)
        Z_PARAM_OPTIONAL
        Z_PARAM_ARRAY(flags)
        Z_PARAM_ARRAY(ids)
        Z_PARAM_LONG(mode)
    ZEND_PARSE_PARAMETERS_END();

    db = vs_compile(patterns, flags, ids, mode, &pattern_count);
    if(db == NULL) {
        RETURN_THROWS();
    }

    intern = Z_VS_DB_P(ZEND_THIS);
    if(intern->db != NULL) {
        hs_free_database(intern->db);
    }
    intern->db = db;
    intern->mode = mode;
    intern->pattern_count = pattern_count;
}

PHP_METHOD(VectorScan_Database, getMode) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_LONG(Z_VS_DB_P(ZEND_THIS)->mode);
}

PHP_METHOD(VectorScan_Database, getPatternCount) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_LONG((zend_long)Z_VS_DB_P(ZEND_THIS)->pattern_count);
}

PHP_METHOD(VectorScan_Database, getSize) {
    size_t size = 0;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_NONE();

    err = hs_database_size(Z_VS_DB_P(ZEND_THIS)->db, &size);
    if(err != HS_SUCCESS) {
        vs_throw_hs_error(err, "Failed to get database size");
        RETURN_THROWS();
    }

    RETURN_LONG((zend_long)size);
}

PHP_METHOD(VectorScan_Database, info) {
    char *info = NULL;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_NONE();

    err = hs_database_info(Z_VS_DB_P(ZEND_THIS)->db, &info);
    if(err != HS_SUCCESS) {
        vs_throw_hs_error(err, "Failed to get database info");
        RETURN_THROWS();
    }

    RETVAL_STRING(info);
    free(info);
}

PHP_METHOD(VectorScan_Database, serialize) {
    char *bytes = NULL;
    size_t length = 0;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_NONE();

    err = hs_serialize_database(Z_VS_DB_P(ZEND_THIS)->db, &bytes, &length);
    if(err != HS_SUCCESS) {
        vs_throw_hs_error(err, "Failed to serialize database");
        RETURN_THROWS();
    }

    RETVAL_STRINGL(bytes, length);
    free(bytes);
}

PHP_METHOD(VectorScan_Database, deserialize) {
    zend_string *data;
    zend_long mode;
    hs_database_t *db = NULL;
    hs_error_t err;
    vs_db_object *intern;

    ZEND_PARSE_PARAMETERS_START(2, 2)
        Z_PARAM_STR(data)
        Z_PARAM_LONG(mode)
    ZEND_PARSE_PARAMETERS_END();

    if(mode != HS_MODE_BLOCK && mode != HS_MODE_STREAM && mode != HS_MODE_VECTORED) {
        zend_argument_value_error(2, "must be MODE_BLOCK, MODE_STREAM or MODE_VECTORED");
        RETURN_THROWS();
    }

    err = hs_deserialize_database(ZSTR_VAL(data), ZSTR_LEN(data), &db);
    if(err != HS_SUCCESS) {
        vs_throw_hs_error(err, "Failed to deserialize database");
        RETURN_THROWS();
    }

    object_init_ex(return_value, vs_db_ce);
    intern = Z_VS_DB_P(return_value);
    intern->db = db;
    intern->mode = mode;
    intern->pattern_count = 0;

    if(EG(exception)) {
        zval_ptr_dtor(return_value);
        RETURN_THROWS();
    }
}

PHP_METHOD(VectorScan_Scanner, __construct) {
    zval *db_zv;
    vs_db_object *db;
    vs_scanner_object *intern;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_OBJECT_OF_CLASS(db_zv, vs_db_ce)
    ZEND_PARSE_PARAMETERS_END();

    db = Z_VS_DB_P(db_zv);
    if(db->mode == HS_MODE_STREAM) {
        zend_value_error("Scanner requires a block or vectored database; use Stream for stream mode");
        RETURN_THROWS();
    }

    intern = Z_VS_SCANNER_P(ZEND_THIS);
    if(intern->scratch != NULL) {
        hs_free_scratch(intern->scratch);
        intern->scratch = NULL;
    }

    err = hs_alloc_scratch(db->db, &intern->scratch);
    if(err != HS_SUCCESS) {
        intern->scratch = NULL;
        vs_throw_hs_error(err, "Failed to allocate scratch space");
        RETURN_THROWS();
    }

    if(intern->db_obj != NULL) {
        OBJ_RELEASE(intern->db_obj);
    }
    intern->db_obj = Z_OBJ_P(db_zv);
    GC_ADDREF(intern->db_obj);
}

PHP_METHOD(VectorScan_Scanner, scan) {
    zend_string *data;
    zval *callback = NULL;
    vs_scanner_object *intern;
    vs_db_object *db;
    vs_match_ctx ctx;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_START(1, 2)
        Z_PARAM_STR(data)
        Z_PARAM_OPTIONAL
        Z_PARAM_ZVAL(callback)
    ZEND_PARSE_PARAMETERS_END();

    if(ZSTR_LEN(data) > UINT32_MAX) {
        zend_argument_value_error(1, "must not exceed %u bytes", UINT32_MAX);
        RETURN_THROWS();
    }

    intern = Z_VS_SCANNER_P(ZEND_THIS);
    db = vs_db_from_obj(intern->db_obj);

    if(db->mode != HS_MODE_BLOCK) {
        zend_value_error("scan() requires a MODE_BLOCK database; use scanVector() for MODE_VECTORED");
        RETURN_THROWS();
    }

    memset(&ctx, 0, sizeof(ctx));
    ctx.collect = 1;
    array_init(&ctx.matches);

    if(!vs_setup_callback(callback, &ctx)) {
        zval_ptr_dtor(&ctx.matches);
        RETURN_THROWS();
    }

    err = hs_scan(db->db, ZSTR_VAL(data), (unsigned int)ZSTR_LEN(data), 0, intern->scratch,
                  vs_on_match, &ctx);

    if(EG(exception)) {
        zval_ptr_dtor(&ctx.matches);
        RETURN_FALSE;
    }
    if(err != HS_SUCCESS && !(err == HS_SCAN_TERMINATED && ctx.halt)) {
        zval_ptr_dtor(&ctx.matches);
        vs_throw_hs_error(err, "Scan failed");
        RETURN_THROWS();
    }

    ZVAL_COPY_VALUE(return_value, &ctx.matches);
}

PHP_METHOD(VectorScan_Scanner, scanCount) {
    zend_string *data;
    vs_scanner_object *intern;
    vs_db_object *db;
    vs_match_ctx ctx;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_STR(data)
    ZEND_PARSE_PARAMETERS_END();

    if(ZSTR_LEN(data) > UINT32_MAX) {
        zend_argument_value_error(1, "must not exceed %u bytes", UINT32_MAX);
        RETURN_THROWS();
    }

    intern = Z_VS_SCANNER_P(ZEND_THIS);
    db = vs_db_from_obj(intern->db_obj);

    if(db->mode != HS_MODE_BLOCK) {
        zend_value_error("scanCount() requires a MODE_BLOCK database");
        RETURN_THROWS();
    }

    memset(&ctx, 0, sizeof(ctx));

    err = hs_scan(db->db, ZSTR_VAL(data), (unsigned int)ZSTR_LEN(data), 0, intern->scratch,
                  vs_on_match, &ctx);

    if(EG(exception)) {
        RETURN_FALSE;
    }
    if(err != HS_SUCCESS) {
        vs_throw_hs_error(err, "Scan failed");
        RETURN_THROWS();
    }

    RETURN_LONG((zend_long)ctx.count);
}

PHP_METHOD(VectorScan_Scanner, scanVector) {
    zval *chunks;
    zval *callback = NULL;
    vs_scanner_object *intern;
    vs_db_object *db;
    vs_match_ctx ctx;
    const char **data = NULL;
    unsigned int *lengths = NULL;
    uint32_t count;
    uint32_t i = 0;
    zval *entry;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_START(1, 2)
        Z_PARAM_ARRAY(chunks)
        Z_PARAM_OPTIONAL
        Z_PARAM_ZVAL(callback)
    ZEND_PARSE_PARAMETERS_END();

    intern = Z_VS_SCANNER_P(ZEND_THIS);
    db = vs_db_from_obj(intern->db_obj);

    if(db->mode != HS_MODE_VECTORED) {
        zend_value_error("scanVector() requires a MODE_VECTORED database");
        RETURN_THROWS();
    }

    count = zend_hash_num_elements(Z_ARRVAL_P(chunks));
    if(count == 0) {
        RETURN_EMPTY_ARRAY();
    }

    data = safe_emalloc(count, sizeof(char *), 0);
    lengths = safe_emalloc(count, sizeof(unsigned int), 0);

    ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(chunks), entry) {
        zval *value = entry;
        ZVAL_DEREF(value);
        if(Z_TYPE_P(value) != IS_STRING) {
            efree(data);
            efree(lengths);
            zend_argument_value_error(1, "must contain only strings");
            RETURN_THROWS();
        }
        if(Z_STRLEN_P(value) > UINT32_MAX) {
            efree(data);
            efree(lengths);
            zend_argument_value_error(1, "chunk at index %u exceeds %u bytes", i, UINT32_MAX);
            RETURN_THROWS();
        }
        data[i] = Z_STRVAL_P(value);
        lengths[i] = (unsigned int)Z_STRLEN_P(value);
        i++;
    } ZEND_HASH_FOREACH_END();

    memset(&ctx, 0, sizeof(ctx));
    ctx.collect = 1;
    array_init(&ctx.matches);

    if(!vs_setup_callback(callback, &ctx)) {
        efree(data);
        efree(lengths);
        zval_ptr_dtor(&ctx.matches);
        RETURN_THROWS();
    }

    err = hs_scan_vector(db->db, data, lengths, count, 0, intern->scratch, vs_on_match, &ctx);

    efree(data);
    efree(lengths);

    if(EG(exception)) {
        zval_ptr_dtor(&ctx.matches);
        RETURN_FALSE;
    }
    if(err != HS_SUCCESS && !(err == HS_SCAN_TERMINATED && ctx.halt)) {
        zval_ptr_dtor(&ctx.matches);
        vs_throw_hs_error(err, "Vector scan failed");
        RETURN_THROWS();
    }

    ZVAL_COPY_VALUE(return_value, &ctx.matches);
}

PHP_METHOD(VectorScan_Stream, __construct) {
    zval *db_zv;
    vs_db_object *db;
    vs_stream_object *intern;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_OBJECT_OF_CLASS(db_zv, vs_db_ce)
    ZEND_PARSE_PARAMETERS_END();

    db = Z_VS_DB_P(db_zv);
    if(db->mode != HS_MODE_STREAM) {
        zend_value_error("Stream requires a MODE_STREAM database");
        RETURN_THROWS();
    }

    intern = Z_VS_STREAM_P(ZEND_THIS);
    if(intern->stream != NULL) {
        hs_close_stream(intern->stream, intern->scratch, NULL, NULL);
        intern->stream = NULL;
    }
    if(intern->scratch != NULL) {
        hs_free_scratch(intern->scratch);
        intern->scratch = NULL;
    }

    err = hs_alloc_scratch(db->db, &intern->scratch);
    if(err != HS_SUCCESS) {
        intern->scratch = NULL;
        vs_throw_hs_error(err, "Failed to allocate scratch space");
        RETURN_THROWS();
    }

    err = hs_open_stream(db->db, 0, &intern->stream);
    if(err != HS_SUCCESS) {
        intern->stream = NULL;
        vs_throw_hs_error(err, "Failed to open stream");
        RETURN_THROWS();
    }

    if(intern->db_obj != NULL) {
        OBJ_RELEASE(intern->db_obj);
    }
    intern->db_obj = Z_OBJ_P(db_zv);
    GC_ADDREF(intern->db_obj);
    intern->closed = 0;
}

PHP_METHOD(VectorScan_Stream, scan) {
    zend_string *data;
    zval *callback = NULL;
    vs_stream_object *intern;
    vs_match_ctx ctx;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_START(1, 2)
        Z_PARAM_STR(data)
        Z_PARAM_OPTIONAL
        Z_PARAM_ZVAL(callback)
    ZEND_PARSE_PARAMETERS_END();

    intern = Z_VS_STREAM_P(ZEND_THIS);
    if(intern->closed || intern->stream == NULL) {
        zend_value_error("Stream is closed");
        RETURN_THROWS();
    }
    if(ZSTR_LEN(data) > UINT32_MAX) {
        zend_argument_value_error(1, "must not exceed %u bytes", UINT32_MAX);
        RETURN_THROWS();
    }

    memset(&ctx, 0, sizeof(ctx));
    ctx.collect = 1;
    array_init(&ctx.matches);

    if(!vs_setup_callback(callback, &ctx)) {
        zval_ptr_dtor(&ctx.matches);
        RETURN_THROWS();
    }

    err = hs_scan_stream(intern->stream, ZSTR_VAL(data), (unsigned int)ZSTR_LEN(data), 0,
                         intern->scratch, vs_on_match, &ctx);

    if(EG(exception)) {
        zval_ptr_dtor(&ctx.matches);
        RETURN_FALSE;
    }
    if(err != HS_SUCCESS && !(err == HS_SCAN_TERMINATED && ctx.halt)) {
        zval_ptr_dtor(&ctx.matches);
        vs_throw_hs_error(err, "Stream scan failed");
        RETURN_THROWS();
    }

    ZVAL_COPY_VALUE(return_value, &ctx.matches);
}

PHP_METHOD(VectorScan_Stream, close) {
    zval *callback = NULL;
    vs_stream_object *intern;
    vs_match_ctx ctx;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_START(0, 1)
        Z_PARAM_OPTIONAL
        Z_PARAM_ZVAL(callback)
    ZEND_PARSE_PARAMETERS_END();

    intern = Z_VS_STREAM_P(ZEND_THIS);
    if(intern->closed || intern->stream == NULL) {
        zend_value_error("Stream is already closed");
        RETURN_THROWS();
    }

    memset(&ctx, 0, sizeof(ctx));
    ctx.collect = 1;
    array_init(&ctx.matches);

    if(!vs_setup_callback(callback, &ctx)) {
        zval_ptr_dtor(&ctx.matches);
        RETURN_THROWS();
    }

    err = hs_close_stream(intern->stream, intern->scratch, vs_on_match, &ctx);
    intern->stream = NULL;
    intern->closed = 1;

    if(EG(exception)) {
        zval_ptr_dtor(&ctx.matches);
        RETURN_FALSE;
    }
    if(err != HS_SUCCESS && err != HS_SCAN_TERMINATED) {
        zval_ptr_dtor(&ctx.matches);
        vs_throw_hs_error(err, "Failed to close stream");
        RETURN_THROWS();
    }

    ZVAL_COPY_VALUE(return_value, &ctx.matches);
}

PHP_METHOD(VectorScan_Stream, reset) {
    zval *callback = NULL;
    vs_stream_object *intern;
    vs_match_ctx ctx;
    hs_error_t err;

    ZEND_PARSE_PARAMETERS_START(0, 1)
        Z_PARAM_OPTIONAL
        Z_PARAM_ZVAL(callback)
    ZEND_PARSE_PARAMETERS_END();

    intern = Z_VS_STREAM_P(ZEND_THIS);
    if(intern->closed || intern->stream == NULL) {
        zend_value_error("Stream is closed");
        RETURN_THROWS();
    }

    memset(&ctx, 0, sizeof(ctx));
    ctx.collect = 1;
    array_init(&ctx.matches);

    if(!vs_setup_callback(callback, &ctx)) {
        zval_ptr_dtor(&ctx.matches);
        RETURN_THROWS();
    }

    err = hs_reset_stream(intern->stream, 0, intern->scratch, vs_on_match, &ctx);

    if(EG(exception)) {
        zval_ptr_dtor(&ctx.matches);
        RETURN_FALSE;
    }
    if(err != HS_SUCCESS && !(err == HS_SCAN_TERMINATED && ctx.halt)) {
        zval_ptr_dtor(&ctx.matches);
        vs_throw_hs_error(err, "Failed to reset stream");
        RETURN_THROWS();
    }

    ZVAL_COPY_VALUE(return_value, &ctx.matches);
}

PHP_METHOD(VectorScan_Stream, isClosed) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_BOOL(Z_VS_STREAM_P(ZEND_THIS)->closed);
}

static const zend_function_entry vs_db_methods[] = {
    ZEND_ME(VectorScan_Database, __construct, arginfo_vs_db_construct, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Database, getMode, arginfo_vs_db_size, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Database, getPatternCount, arginfo_vs_db_size, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Database, getSize, arginfo_vs_db_size, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Database, info, arginfo_vs_db_info, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Database, serialize, arginfo_vs_db_serialize, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Database, deserialize, arginfo_vs_db_deserialize, ZEND_ACC_PUBLIC | ZEND_ACC_STATIC)
    ZEND_FE_END
};

static const zend_function_entry vs_scanner_methods[] = {
    ZEND_ME(VectorScan_Scanner, __construct, arginfo_vs_scanner_construct, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Scanner, scan, arginfo_vs_scan, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Scanner, scanCount, arginfo_vs_scan_count, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Scanner, scanVector, arginfo_vs_scan_vector, ZEND_ACC_PUBLIC)
    ZEND_FE_END
};

static const zend_function_entry vs_stream_methods[] = {
    ZEND_ME(VectorScan_Stream, __construct, arginfo_vs_stream_construct, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Stream, scan, arginfo_vs_scan, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Stream, close, arginfo_vs_stream_control, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Stream, reset, arginfo_vs_stream_control, ZEND_ACC_PUBLIC)
    ZEND_ME(VectorScan_Stream, isClosed, arginfo_vs_stream_is_closed, ZEND_ACC_PUBLIC)
    ZEND_FE_END
};

static const zend_function_entry vectorscan_functions[] = {
    ZEND_FE(vectorscan_version, arginfo_vs_version)
    ZEND_FE(vectorscan_valid_platform, arginfo_vs_version)
    ZEND_FE_END
};

PHP_MINIT_FUNCTION(vectorscan) {
    zend_class_entry ce;

    INIT_NS_CLASS_ENTRY(ce, "VectorScan", "Database", vs_db_methods);
    vs_db_ce = zend_register_internal_class(&ce);
    vs_db_ce->create_object = vs_db_create_object;

    memcpy(&vs_db_handlers, zend_get_std_object_handlers(), sizeof(zend_object_handlers));
    vs_db_handlers.offset = XtOffsetOf(vs_db_object, std);
    vs_db_handlers.free_obj = vs_db_free_obj;
    vs_db_handlers.clone_obj = NULL;

    zend_declare_class_constant_long(vs_db_ce, "MODE_BLOCK", sizeof("MODE_BLOCK") - 1, HS_MODE_BLOCK);
    zend_declare_class_constant_long(vs_db_ce, "MODE_STREAM", sizeof("MODE_STREAM") - 1, HS_MODE_STREAM);
    zend_declare_class_constant_long(vs_db_ce, "MODE_VECTORED", sizeof("MODE_VECTORED") - 1, HS_MODE_VECTORED);

    zend_declare_class_constant_long(vs_db_ce, "FLAG_CASELESS", sizeof("FLAG_CASELESS") - 1, HS_FLAG_CASELESS);
    zend_declare_class_constant_long(vs_db_ce, "FLAG_DOTALL", sizeof("FLAG_DOTALL") - 1, HS_FLAG_DOTALL);
    zend_declare_class_constant_long(vs_db_ce, "FLAG_MULTILINE", sizeof("FLAG_MULTILINE") - 1, HS_FLAG_MULTILINE);
    zend_declare_class_constant_long(vs_db_ce, "FLAG_SINGLEMATCH", sizeof("FLAG_SINGLEMATCH") - 1, HS_FLAG_SINGLEMATCH);
    zend_declare_class_constant_long(vs_db_ce, "FLAG_ALLOWEMPTY", sizeof("FLAG_ALLOWEMPTY") - 1, HS_FLAG_ALLOWEMPTY);
    zend_declare_class_constant_long(vs_db_ce, "FLAG_UTF8", sizeof("FLAG_UTF8") - 1, HS_FLAG_UTF8);
    zend_declare_class_constant_long(vs_db_ce, "FLAG_UCP", sizeof("FLAG_UCP") - 1, HS_FLAG_UCP);
    zend_declare_class_constant_long(vs_db_ce, "FLAG_PREFILTER", sizeof("FLAG_PREFILTER") - 1, HS_FLAG_PREFILTER);
    zend_declare_class_constant_long(vs_db_ce, "FLAG_SOM_LEFTMOST", sizeof("FLAG_SOM_LEFTMOST") - 1, HS_FLAG_SOM_LEFTMOST);

    INIT_NS_CLASS_ENTRY(ce, "VectorScan", "Scanner", vs_scanner_methods);
    vs_scanner_ce = zend_register_internal_class(&ce);
    vs_scanner_ce->create_object = vs_scanner_create_object;

    memcpy(&vs_scanner_handlers, zend_get_std_object_handlers(), sizeof(zend_object_handlers));
    vs_scanner_handlers.offset = XtOffsetOf(vs_scanner_object, std);
    vs_scanner_handlers.free_obj = vs_scanner_free_obj;
    vs_scanner_handlers.clone_obj = NULL;

    INIT_NS_CLASS_ENTRY(ce, "VectorScan", "Stream", vs_stream_methods);
    vs_stream_ce = zend_register_internal_class(&ce);
    vs_stream_ce->create_object = vs_stream_create_object;

    memcpy(&vs_stream_handlers, zend_get_std_object_handlers(), sizeof(zend_object_handlers));
    vs_stream_handlers.offset = XtOffsetOf(vs_stream_object, std);
    vs_stream_handlers.free_obj = vs_stream_free_obj;
    vs_stream_handlers.clone_obj = NULL;

    return SUCCESS;
}

PHP_MINFO_FUNCTION(vectorscan) {
    php_info_print_table_start();
    php_info_print_table_header(2, "vectorscan support", "enabled");
    php_info_print_table_row(2, "extension version", PHP_VECTORSCAN_VERSION);
    php_info_print_table_row(2, "vectorscan version", hs_version());
    php_info_print_table_row(2, "valid platform", hs_valid_platform() == HS_SUCCESS ? "yes" : "no");
    php_info_print_table_end();
}

zend_module_entry vectorscan_module_entry = {
    STANDARD_MODULE_HEADER,
    "vectorscan",
    vectorscan_functions,
    PHP_MINIT(vectorscan),
    NULL,
    NULL,
    NULL,
    PHP_MINFO(vectorscan),
    PHP_VECTORSCAN_VERSION,
    STANDARD_MODULE_PROPERTIES
};

#ifdef COMPILE_DL_VECTORSCAN
#ifdef ZTS
ZEND_TSRMLS_CACHE_DEFINE()
#endif
ZEND_GET_MODULE(vectorscan)
#endif
