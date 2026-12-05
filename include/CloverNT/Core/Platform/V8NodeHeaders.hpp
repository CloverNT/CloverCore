#pragma once

#if __has_include(<QQNT/v8-cppgc.h>)
    #include <QQNT/v8-cppgc.h>
#elif __has_include(<v8-cppgc.h>)
    #include <v8-cppgc.h>
#else
    #include <v8.h>
#endif

#if __has_include(<QQNT/node.h>)
    #include <QQNT/node.h>
#elif __has_include(<node.h>)
    #include <node.h>
#endif

#if __has_include(<QQNT/uv.h>)
    #include <QQNT/uv.h>
#elif __has_include(<uv.h>)
    #include <uv.h>
#endif
