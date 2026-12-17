// Copyright 2013 The Flutter Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// Fails if an ELF shared library exports any libunwind symbol.
//
// The engine statically links libunwind on Linux (`--unwindlib=libunwind` in
// //build/config/compiler). If its symbols reach the dynamic symbol table,
// the embedder library, loaded before libgcc_s, interposes on the host
// process's unwinder: libstdc++ binds `_Unwind_RaiseException` to the
// engine's copy while still taking `_Unwind_GetIPInfo` and
// `_Unwind_Resume_or_Rethrow` from libgcc_s, the mixed unwinder finds no
// catch handler, and any C++ throw in the process, caught or not, ends in
// std::terminate.
//
// This is the unwinder half of upstream's
// testing/symbols/check_forbidden_native_symbols.dart (flutter/flutter
// 203c0c42cf8, #196451), which the 3.50.3 engine predates. Replace this file
// with that one when the engine moves past it.

import 'dart:convert';
import 'dart:io';

/// Prefixes of the symbols that libunwind defines: the `_Unwind_*` ABI, the
/// `unw_*` API and its `__unw_*` implementation, and the
/// `__register_frame*`/`__deregister_frame*` frame registration functions.
const List<String> unwindSymbolPrefixes = <String>[
  '_Unwind_',
  'unw_',
  '__unw_',
  '__register_frame',
  '__deregister_frame',
];

/// Checks the dynamic symbol table of the ELF shared library at [binaryPath]
/// using `llvm-nm` at [nmPath] and returns `true` if it doesn't export any
/// unwinder symbols.
bool checkNoExportedUnwindSymbols({required String nmPath, required String binaryPath}) {
  final ProcessResult nmResult = Process.runSync(nmPath, <String>[
    '--dynamic',
    '--defined-only',
    binaryPath,
  ]);
  if (nmResult.exitCode != 0) {
    stderr.writeln(
      'ERROR: failed to execute "$nmPath --dynamic --defined-only $binaryPath":\n'
      '${nmResult.stderr}',
    );
    return false;
  }

  final found = <String>[
    for (final String line in LineSplitter.split(nmResult.stdout as String))
      if (unwindSymbolPrefixes.any(line.trim().split(RegExp(r'\s+')).last.startsWith)) line,
  ];

  if (found.isNotEmpty) {
    stderr.writeln('ERROR: $binaryPath exports unwinder symbols:');
    for (final symbol in found) {
      stderr.writeln('  - $symbol');
    }
    stderr.writeln(
      "These interpose on the host process's unwinder and break C++ exceptions "
      'in the app and its plugins. Hide them, for example with -Wl,--exclude-libs.',
    );
    return false;
  }

  return true;
}

void _printUsage() {
  stderr.writeln(
    'Usage: dart check_no_exported_unwind_symbols.dart '
    '--nm <path> --library <path> [--stamp <path>]',
  );
}

void main(List<String> arguments) {
  String? nmPath;
  String? binaryPath;
  String? stampPath;

  for (var i = 0; i < arguments.length; i++) {
    final String arg = arguments[i];
    if ((arg == '--nm' || arg == '--library' || arg == '--stamp') && i + 1 < arguments.length) {
      final String value = arguments[++i];
      switch (arg) {
        case '--nm':
          nmPath = value;
        case '--library':
          binaryPath = value;
        case '--stamp':
          stampPath = value;
      }
    } else {
      stderr.writeln('ERROR: unknown or incomplete argument: $arg');
      _printUsage();
      exit(1);
    }
  }

  if (nmPath == null || binaryPath == null) {
    _printUsage();
    exit(1);
  }

  if (!checkNoExportedUnwindSymbols(nmPath: nmPath, binaryPath: binaryPath)) {
    exit(1);
  }

  if (stampPath != null) {
    File(stampPath).writeAsStringSync('');
  }
}
