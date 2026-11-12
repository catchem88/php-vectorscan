PHP_ARG_WITH([vectorscan],
  [for vectorscan support],
  [AS_HELP_STRING([--with-vectorscan[=DIR]],
    [Include vectorscan support. DIR is the vectorscan install prefix (default: /usr/local)])],
  [yes])

if test "$PHP_VECTORSCAN" != "no"; then
  if test "$PHP_VECTORSCAN" = "yes"; then
    if test -n "$VECTORSCAN_DIR"; then
      VECTORSCAN_PREFIX="$VECTORSCAN_DIR"
    else
      VECTORSCAN_PREFIX=/usr/local
    fi
  else
    VECTORSCAN_PREFIX="$PHP_VECTORSCAN"
  fi

  if test ! -f "$VECTORSCAN_PREFIX/include/hs/hs.h"; then
    AC_MSG_ERROR([vectorscan headers not found in $VECTORSCAN_PREFIX/include/hs])
  fi

  PHP_ADD_INCLUDE([$VECTORSCAN_PREFIX/include])
  PHP_ADD_LIBRARY_WITH_PATH(hs, [$VECTORSCAN_PREFIX/lib], VECTORSCAN_SHARED_LIBADD)
  PHP_SUBST(VECTORSCAN_SHARED_LIBADD)

  LDFLAGS="$LDFLAGS -Wl,-rpath,'\$\$ORIGIN'"

  AC_DEFINE(HAVE_VECTORSCAN, 1, [Whether vectorscan support is enabled])

  PHP_NEW_EXTENSION(vectorscan, vectorscan.c, $ext_shared)
fi
