#define PASSTRUE_VERSION_STR "0.1.2"
#define PASSTRUE_FILE_VERSION 0,1,2,0
#define PASSTRUE_FILE_VERSION_STR "0.1.2.0"

/* Numeric Windows file versions are independent of rolling build identity. */
#ifndef PASSTRUE_COMMIT
#define PASSTRUE_COMMIT local
#endif
#define PT_STRING_IMPL(x) #x
#define PT_STRING(x) PT_STRING_IMPL(x)
#define PASSTRUE_BUILD_STR PASSTRUE_VERSION_STR "+" PT_STRING(PASSTRUE_COMMIT)
