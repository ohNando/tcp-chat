#!/bin/sh
# The desktop app is written in C. Only the files that call Dear ImGui are
# C++, and they are written like C (see App/README.md). This check fails
# when modern C++ creeps back in.
cd "$(dirname "$0")/.." || exit 2
status=0

check() { # pattern, what to do instead
    if grep -nE "$1" src/*.c src/*.h src/*.cpp tests/*.c | grep -v '^src/imconfig_app\.h:'; then
        echo "  ^ $2"
        status=1
    fi
}

check 'std::' 'use C: char arrays, fixed arrays, malloc'
check '#include <[a-z_]+>' 'include C headers (<stdio.h>, not <cstdio> or <string>)'
check '^[[:space:]]*(class|namespace|template)\b|\benum class\b' 'use struct, plain functions and plain enum'
check '\bauto\b|\[[&=a-z_, ]*\][[:space:]]*\(' 'no auto or lambdas: use a static function'
check '\bnullptr\b|(static|reinterpret|const|dynamic)_cast' 'use NULL and C casts'

[ $status -eq 0 ] && echo "C style: ok"
exit $status
