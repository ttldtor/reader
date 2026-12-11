#!/usr/bin/env python3
# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Generate Reader's embedded Lexilla/SciTE language catalogue.

Command: python tools/generate_syntax_catalog.py --lexilla-dir DIR --scite-dir DIR --output FILE
Inputs: pinned upstream Lexilla source and permissively licensed SciTE property files.
Output: deterministic C++ language/keyword tables; no downloads or subprocesses.
Exit codes: 0 success/help; 1 invalid upstream data or I/O; 2 invalid arguments.
"""
import argparse
import json
import re
from pathlib import Path

NORMAL_NAMES = {'cs': 'csharp', 'js': 'javascript', 'py': 'python', 'rb': 'ruby',
                'pl': 'perl', 'ps1': 'powershell', 'caml': 'ocaml', 'vb': 'visualbasic'}
EXTRA_PROFILES = {
    'c': ('cpp', 'cpp'), 'csharp': ('cpp', 'cs'), 'java': ('cpp', 'java'),
    'javascript': ('cpp', 'js'), 'typescript': ('cpp', 'js'),
    'objective-c': ('cpp', 'cpp'), 'go': ('cpp', 'go'),
    'scheme': ('lisp', 'scheme'), 'ocaml': ('caml', 'caml'),
    'console': ('bash', 'sh'), 'html': ('hypertext', 'html'),
    'plain': ('null', ''), 'c-like': ('cpp', 'cpp'), 'ml-like': ('caml', 'caml'),
    'lisp-like': ('lisp', 'scheme'), 'shell-like': ('bash', 'sh'),
    'markup': ('hypertext', 'html'), 'ini': ('props', 'ini'), 'mbox': ('null', ''),
    'kotlin': ('cpp', 'kotlin'), 'swift': ('cpp', 'swift'),
    'scala': ('cpp', 'scala'), 'groovy': ('cpp', 'groovy'),
    'solidity': ('cpp', 'solidity'), 'elixir': ('ruby', 'elixir'),
    'clojure': ('lisp', 'clojure'), 'php': ('phpscript', 'php'),
    'dockerfile': ('bash', 'dockerfile'), 'vue': ('hypertext', 'html'),
    'svelte': ('hypertext', 'html'), 'visualbasic': ('vb', 'vb'),
}


# These concise language keyword facts supplement modes absent from the pinned SciTE corpus.
SUPPLEMENTAL_KEYWORDS = {
    'kotlin': 'as break class continue do else false for fun if in interface is null object package return super this throw true try typealias typeof val var when while by catch constructor delegate dynamic field file finally get import init param property receiver set setparam where actual abstract annotation companion const crossinline data enum expect external final infix inline inner internal lateinit noinline open operator out override private protected public reified sealed suspend tailrec vararg',
    'scala': 'abstract case catch class def do else extends false final finally for forSome if implicit import lazy match new null object override package private protected return sealed super this throw trait try true type val var while with yield given using enum export then end opaque inline transparent extension derives',
    'groovy': 'as assert break case catch class const continue def default do else enum extends false final finally for goto if implements import in instanceof interface native new null package private protected public return static strictfp super switch synchronized this throw throws trait transient true try void volatile while',
    'solidity': 'abstract address anonymous as assembly bool break bytes calldata catch constant constructor continue contract delete do else emit enum event external fallback false for function if immutable import indexed interface internal is library mapping memory modifier new override payable pragma private public pure receive require return returns revert storage string struct super this throw true try type uint using var view virtual while',
    'elixir': 'after alias and case catch cond def defdelegate defexception defguard defimpl defmacro defmodule defp defprotocol defstruct do else end false fn for if import in nil not or quote raise receive require rescue super throw true try unless unquote use when with',
    'clojure': 'and apply as-> assoc atom binding case catch comment cond conj cons count dec declare def defmacro defmethod defmulti defn defn- defonce defrecord deftype do doseq dotimes doto drop else empty? false filter finally fn for get if if-let if-not inc into keyword lazy-seq let letfn loop map mapcat namespace new nil not ns or partial quote recur reduce remove require rest seq set set! some sort str struct super swap! take throw true try use var vector when when-let while',
    'dockerfile': 'ADD ARG CMD COPY ENTRYPOINT ENV EXPOSE FROM HEALTHCHECK LABEL MAINTAINER ONBUILD RUN SHELL STOPSIGNAL USER VOLUME WORKDIR',
    'typescript': 'abstract any as asserts async await bigint boolean break case catch class const constructor continue debugger declare default delete do else enum export extends false finally for from function get global if implements import in infer instanceof interface is keyof let module namespace never new null number object of override package private protected public readonly require return set static string super switch symbol this throw true try type typeof undefined unique unknown var void while with yield',
}


def properties(path):
    result = {}
    pending = ''
    for physical in path.read_text(encoding='utf-8-sig', errors='replace').splitlines():
        line = pending + physical.strip()
        if line.endswith('\\'):
            pending = line[:-1] + ' '
            continue
        pending = ''
        if not line or line.startswith('#') or '=' not in line:
            continue
        key, value = line.split('=', 1)
        result[key.strip()] = value.strip()
    return result


def expand(value, values, depth=0):
    if depth > 32:
        return ''
    return re.sub(r'\$\(([^)]+)\)', lambda m: expand(values.get(m[1], ''), values, depth + 1), value)


def generate(lexilla, scite):
    modules = {}
    for path in sorted((lexilla / 'lexers').glob('Lex*.cxx')):
        for symbol, name in re.findall(r'\bLexerModule\s+(\w+)\s*\(\s*[^,]+,\s*[^,]+,\s*"([^"]+)"', path.read_text(encoding='utf-8', errors='replace')):
            modules[symbol] = name
    registration = (lexilla / 'src/Lexilla.cxx').read_text(encoding='utf-8')
    registered = re.findall(r'extern const LexerModule (\w+);', registration)
    missing = [name for name in registered if name not in modules]
    if missing:
        raise ValueError('Unrecognized lexer registrations: ' + ', '.join(missing))
    lexer_names = sorted({modules[name] for name in registered})
    all_values = {}
    files = []
    for path in sorted((scite / 'src').glob('*.properties')):
        values = properties(path)
        files.append((path, values))
        all_values.update(values)
    profiles = {}
    defaults = {}
    for path, values in files:
        expanded_values = dict(all_values)
        expanded_values.update(values)
        for key, lexer_raw in values.items():
            if not key.startswith('lexer.'):
                continue
            lexer = expand(lexer_raw, expanded_values)
            if lexer not in lexer_names:
                continue
            pattern = key[len('lexer.'):]
            expanded_pattern = set(expand(pattern, expanded_values).split(';')) - {''}
            words = [''] * 9
            word_scores = [0] * 9
            for keyword_key, raw_words in values.items():
                match = re.fullmatch(r'keywords([2-9]?)\.(.+)', keyword_key)
                if not match:
                    continue
                candidate = set(expand(match[2], expanded_values).split(';')) - {''}
                score = 3 if pattern == match[2] else 2 if expanded_pattern and expanded_pattern == candidate else 1 if expanded_pattern & candidate else 0
                index = int(match[1] or '1') - 1
                if score > word_scores[index]:
                    words[index] = ' '.join(expand(raw_words, expanded_values).split())
                    word_scores[index] = score
            macro = re.fullmatch(r'\$\(file\.patterns\.([^)]+)\)', pattern)
            profile = macro[1] if macro else path.stem
            profiles[(lexer, profile)] = words
            if lexer not in defaults or profile == lexer or (profile == 'py' and lexer == 'python'):
                defaults[lexer] = words
    records = {name.lower(): (name, defaults.get(name, [''] * 9)) for name in lexer_names if name != 'null'}
    for canonical, (lexer, profile) in EXTRA_PROFILES.items():
        if lexer not in lexer_names:
            raise ValueError('Missing required lexer: ' + lexer)
        records[canonical] = (lexer, profiles.get((lexer, profile), defaults.get(lexer, [''] * 9)))
    for name, keywords in SUPPLEMENTAL_KEYWORDS.items():
        lexer, words = records[name]
        words = list(words)
        # Kotlin has no pinned SciTE profile; cpp fallback lists belong to other languages.
        if name == 'kotlin':
            words = [''] * 9
        words[0] = keywords
        records[name] = (lexer, words)
    # Explicit language aliases select their own canonical entry, not a broad lexer family.
    aliases = dict(NORMAL_NAMES)
    aliases.update({'c++': 'cpp', 'cplusplus': 'cpp', 'cc': 'cpp', 'cxx': 'cpp',
                    'c#': 'csharp', 'c-sharp': 'csharp', 'c sharp': 'csharp',
                    'f#': 'fsharp', 'f-sharp': 'fsharp', 'jscript': 'javascript',
                    'ecmascript': 'javascript', 'node': 'javascript', 'nodejs': 'javascript',
                    'ts': 'typescript', 'py3': 'python', 'python3': 'python',
                    'pycon': 'python', 'python-console': 'python', 'python-repl': 'python',
                    'doscon': 'batch',
                    'shell': 'bash', 'sh': 'bash', 'shell-session': 'console',
                    'shellsession': 'console', 'shell session': 'console',
                    'shellscript': 'bash', 'ps': 'powershell', 'ps1': 'powershell',
                    'caml': 'ocaml', 'common-lisp': 'lisp', 'clisp': 'lisp',
                    'racket': 'scheme', 'scm': 'scheme', 'ss': 'scheme',
                    'html5': 'html', 'xhtml': 'html', 'xml': 'xml',
                    'text': 'plain', 'plaintext': 'plain', 'txt': 'plain', 'none': 'plain',
                    'null': 'plain', 'vb': 'visualbasic', 'vbnet': 'visualbasic',
                    'vb.net': 'visualbasic', 'visual basic': 'visualbasic',
                    'objectivec': 'objective-c', 'objc': 'objective-c',
                    'md': 'markdown', 'fs': 'fsharp', 'standardml': 'sml', 'standard ml': 'sml', 'ml': 'ml-like', 'golang': 'go', 'kt': 'kotlin', 'kts': 'kotlin', 'ex': 'elixir', 'exs': 'elixir', 'clj': 'clojure', 'cljs': 'clojure', 'asm': 'asm', 'assembly': 'asm', 'vuejs': 'vue', 'yml': 'yaml', 'dos': 'batch', 'cmd': 'batch',
                    'elisp': 'lisp', 'emacs-lisp': 'lisp', 'make': 'makefile',
                    'c-like': 'c-like', 'ml-like': 'ml-like', 'lisp-like': 'lisp-like',
                    'shell-like': 'shell-like', 'markdown': 'markdown'})
    aliases = {key: value for key, value in aliases.items() if value in records}
    q = lambda value: json.dumps(value, ensure_ascii=True)
    output = ['// Generated by tools/generate_syntax_catalog.py; do not edit.',
              '// Keyword data: SciTE, Copyright Neil Hodgson and contributors.',
              '// See src/syntax/NOTICE.md and the upstream permissive License.txt.',
              'inline constexpr LanguageRecord LANGUAGE_RECORDS[] = {']
    for name, (lexer, words) in sorted(records.items()):
        output.append('  {' + q(name) + ', ' + q(lexer) + ', {' + ', '.join(q(word) for word in words) + '}},')
    output.append('};\ninline constexpr CodeLanguage LANGUAGE_CATALOGUE[] = {')
    for name, (lexer, _) in sorted(records.items()):
        output.append('  {' + q(name) + ', ' + q(lexer) + '},')
    output.append('};\ninline constexpr Alias LANGUAGE_ALIASES[] = {')
    for alias, canonical in sorted(aliases.items()):
        output.append('  {' + q(alias) + ', ' + q(canonical) + '},')
    output.append('};\n')
    return '\n'.join(output), len(records), sum(any(words) for _, words in records.values())


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--lexilla-dir', type=Path, required=True, help='Pinned Lexilla source directory')
    parser.add_argument('--scite-dir', type=Path, required=True, help='Pinned permissive SciTE source directory')
    parser.add_argument('--output', type=Path, required=True, help='C++ include file to overwrite')
    args = parser.parse_args()
    try:
        text, count, keywords = generate(args.lexilla_dir, args.scite_dir)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text, encoding='utf-8', newline='\n')
        print(f'Generated {count} canonical modes; {keywords} have SciTE or first-party keyword lists.')
        return 0
    except (OSError, ValueError) as error:
        parser.exit(1, str(error) + '\n')


if __name__ == '__main__':
    raise SystemExit(main())
