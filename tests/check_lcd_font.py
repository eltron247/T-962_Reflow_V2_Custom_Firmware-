"""Check the LCD sources in both builds, including screens a host run never visits."""

from pathlib import Path
import re
import subprocess
import sys
import tempfile


STRING = r'"(?:[^"\\]|\\.)*"'
CHAR = r"'(?:[^'\\]|\\.)+'"
STRINGS = rf"(?:{STRING}\s*)+"
LCD_TOKEN = re.compile(
    rf"\bsnprintf\s*\([^,]+,\s*(?:sizeof\s*\([^()]+\)|[^,()]+),\s*"
    rf"(?P<format>{STRINGS})"
    rf"|(?P<string>{STRINGS})|(?P<char>{CHAR})"
)


def preprocess(compiler, path, flags):
    output = subprocess.check_output(
        [*compiler, "-E", "-Itests/host", "-IInc", *flags, path], text=True
    )
    # Ignore included headers while retaining literals from expanded macros.
    lines = []
    current_path = ""
    for line in output.splitlines():
        marker = re.match(r'^# \d+ "([^"]+)"', line)
        if marker:
            current_path = marker[1]
        elif current_path == path:
            lines.append(line)
    return "\n".join(lines)


def arguments(source, start):
    """The argument texts of the call whose opening parenthesis is just before start."""
    depth, quote, parts, current, i = 0, "", [], "", start
    while i < len(source):
        c = source[i]
        if quote:
            if c == "\\":
                current += source[i:i + 2]
                i += 2
                continue
            if c == quote:
                quote = ""
        elif c in "\"'":
            quote = c
        elif c == "(":
            depth += 1
        elif c == ")":
            if depth == 0:
                return parts + [current.strip()]
            depth -= 1
        elif c == "," and depth == 0:
            parts.append(current.strip())
            current, i = "", i + 1
            continue
        current += c
        i += 1
    raise ValueError("Unterminated call in the LCD source")


def small_checks(ui):
    """Everything drawn with the 3x5 font: literal arguments of its writers, and the formats of `tiny`."""
    checks = []
    for name, text_arguments in (("LCD_Small", (2,)), ("UI_DrawBox", (3, 4)), ("UI_DrawFieldBox", (1,)), ("UI_AboutReset", (3,))):
        calls = 0
        for call in re.finditer(rf"\b{name}\s*\(", ui):
            if re.search(r"\bstatic\s+void\s+$", ui[:call.start()]):
                continue  # The definition.
            args = arguments(ui, call.end())
            calls += 1
            for index in text_arguments:
                text = args[index]
                literals = re.findall(STRING, text)
                # The writers pass their own text parameter on; any other variable must be `tiny`, or `difference`, a
                # temperature difference with its unit, whose characters are audited below.
                if not literals and text not in ("tiny", "difference", "tune->name", "NULL", "((void *)0)", "top",
                                                 "bottom"):
                    raise ValueError(f"Unaudited small text: {name}(..., {text}, ...)")
                checks += [f'check_small({literal}, "{name}");' for literal in literals]
        if not calls:
            raise ValueError(f"LCD audit found no call of {name}")
    formats = 0
    for call in re.finditer(r"\bsnprintf\s*\(\s*tiny\s*,", ui):
        args = arguments(ui, ui.index("(", call.start()) + 1)
        checks.append(f"check_small_format({args[2]});")
        formats += 1
    if not formats:
        raise ValueError("LCD audit found no small format")
    return checks


def check_build(compiler, binary, flags):
    ui = preprocess(compiler, "Src/ui.c", flags)
    font = re.search(r"static uint8_t Font5x7_GetColumn\([^;]*?\)\s*\{.*?^}", ui, re.S | re.M)
    if not font:
        raise ValueError("Could not locate the LCD font definition")
    ui = ui[:font.start()] + ui[font.end():]
    # The name writer uses character literals for ASCII case conversion.
    ui = re.sub(r"static void LCD_BufferWriteName\([^;]*?\)\s*\{.*?^}", "", ui, flags=re.S | re.M)
    small_font = re.search(r"static uint16_t Font3x5_Glyph\([^;]*?\)\s*\{.*?^}", ui, re.S | re.M)
    if not small_font:
        raise ValueError("Could not locate the small font definition")
    ui = ui[:small_font.start()] + ui[small_font.end():]
    checks = small_checks(ui)
    formats = 0
    for token in LCD_TOKEN.finditer(ui):
        value = token.group().strip()
        if token.group("format"):
            checks.append(f'check_format({token.group("format").strip()});')
            formats += 1
        elif token.group("char"):
            checks.append(f"check((const char[]){{{value}, 0}}, \"UI character\");")
        else:
            checks.append(f'check({value}, "UI string");')
    if formats != len(re.findall(r"\bsnprintf\s*\(", ui)):
        raise ValueError("LCD audit could not identify every snprintf format")

    # UI_WriteValue draws a tune's name in the small font. The names are the only strings in tunes.c.
    names = re.findall(STRINGS, preprocess(compiler, "Src/tunes.c", flags))
    if not names:
        raise ValueError("LCD audit found no tune name")
    checks += [f'check_small({name.strip()}, "tune name");' for name in names]
    checks.append('check_small("-0123456789.CF", "temperature difference");')
    profiles = preprocess(compiler, "Src/profiles.c", flags)
    for name in re.findall(rf"\.name\s*=\s*({STRINGS})", profiles):
        checks.append(f'check({name.strip()}, "profile name");')
    storage = preprocess(compiler, "Src/storage.c", flags)
    for op in re.findall(CHAR, storage):
        checks.append(f'check((const char[]){{{op}, 0}}, "EEPROM status character");')

    source = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
""" + font.group() + small_font.group() + r"""

static void check_small(const char *text, const char *context)
{
    for (; *text; ++text) {
        unsigned glyph = Font3x5_Glyph(*text);
        if ((*text != ' ' && glyph == 0) || (*text != '?' && glyph == Font3x5_Glyph('?'))) {
            fprintf(stderr, "Missing small glyph 0x%02X in %s (at \"%s\")\n",
                    (unsigned char)*text, context, text);
            exit(1);
        }
    }
}

static void check_small_format(const char *format)
{
    for (const char *p = format; *p; ++p) {
        if (*p != '%') {
            check_small((const char[]){*p, 0}, format);
            continue;
        }
        ++p;
        if (*p == '%') {
            check_small("%", format);
            continue;
        }
        p += strspn(p, "-0123456789.l");
        switch (*p) {
        case 'd': check_small("-0123456789", format); break;
        case 'u': check_small("0123456789", format); break;
        default:
            fprintf(stderr, "Unaudited small conversion in \"%s\"\n", format);
            exit(1);
        }
    }
}

static void check(const char *text, const char *context)
{
    for (; *text; ++text) {
        unsigned pixels = 0;
        for (uint8_t col = 0; col < 5; ++col)
            pixels |= Font5x7_GetColumn(*text, col);
        unsigned differs = 0;
        for (uint8_t col = 0; col < 5; ++col)
            differs |= Font5x7_GetColumn(*text, col) ^ Font5x7_GetColumn('?', col);
        if ((*text != ' ' && pixels == 0) || (*text != '?' && differs == 0)) {
            fprintf(stderr, "Missing LCD glyph 0x%02X in %s (at \"%s\")\n",
                    (unsigned char)*text, context, text);
            exit(1);
        }
    }
}

static void check_format(const char *format)
{
    for (const char *p = format; *p; ++p) {
        if (*p != '%') {
            check((const char[]){*p, 0}, format);
            continue;
        }
        ++p;
        if (*p == '%') {
            check("%", format);
            continue;
        }
        p += strspn(p, "-0123456789.l");
        switch (*p) {
        case 'd': check("-0123456789", format); break;
        case 'u': check("0123456789", format); break;
        case 'X': check("0123456789ABCDEF", format); break;
        case 's': case 'c': break; /* Arguments are audited at their sources. */
        default:
            fprintf(stderr, "Unaudited LCD conversion in \"%s\"\n", format);
            exit(1);
        }
    }
}

int main(void)
{
    for (unsigned byte = ' '; byte <= '~'; ++byte) {
        if (byte < 'a' || byte > 'z')
            check((const char[]){(char)byte, 0}, "profile name ASCII");
    }
    for (unsigned byte = 0; byte <= 255; ++byte) {
        if (byte >= ' ' && byte <= '~')
            continue;
        for (uint8_t col = 0; col < 5; ++col)
            if (Font5x7_GetColumn((char)byte, col) != Font5x7_GetColumn('?', col)) {
                fprintf(stderr, "Expected '?' for LCD byte 0x%02X\n", byte);
                return 1;
            }
    }
""" + "\n".join("    " + check for check in checks) + "\n    check_small(\"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 :-./%\", \"small font set\");\n    return 0;\n}\n"
    subprocess.run(
        [*compiler, "-std=gnu11", "-x", "c", "-o", str(binary), "-"],
        input=source, text=True, check=True,
    )
    subprocess.run([str(binary)], check=True)
    print("PASS LCD glyph coverage (" + ("freeze check" if flags else "normal build") + ")")


with tempfile.TemporaryDirectory() as directory:
    for flags in ([], ["-DFREEZE_CHECK"]):
        check_build(sys.argv[1:], Path(directory) / "check-lcd-font", flags)
