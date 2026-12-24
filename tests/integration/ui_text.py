"""Desktop text encoding (#180): juce::String(const char*) reads every byte as one character.

Fails on a string literal with a non-ASCII character outside juce::String::fromUTF8, and on an exception text that
reaches the interface without error_text.
"""
import pathlib
import re
import sys

LITERAL = re.compile(r'(?P<prefix>fromUTF8\(\s*)?(?P<text>"(?:\\.|[^"\\\n])*")')
WHAT = re.compile(r"\.what\(\)")
# These hold std::string outcomes for agents and convert them where the reply is built.
STANDARD_TEXT = re.compile(r"outcome\.error = \w+\.what\(\);")


def problems(name, source):
    found = []
    for number, line in enumerate(source.splitlines(), 1):
        code = re.sub(r"^\s*//.*", "", line)
        for literal in LITERAL.finditer(code):
            if not literal["text"].isascii() and not literal["prefix"]:
                found.append(f"{name}:{number}: non-ASCII literal without fromUTF8: {literal['text']}")
        if name.endswith(("core/Text.hpp", "core/LiveSession.cpp")):
            continue
        if WHAT.search(code) and not STANDARD_TEXT.search(code):
            found.append(f"{name}:{number}: use error_text for an exception shown in the interface")
    return found


def main():
    assert problems("a.cpp", 'menu.addItem(1, "Rename\u2026");')
    assert not problems("a.cpp", 'menu.addItem(1, juce::String::fromUTF8("Rename\u2026")); // \u2026')
    assert problems("a.cpp", "report(e.what());")
    assert not problems("a.cpp", "report(error_text(e));")
    root = pathlib.Path(sys.argv[1])
    files = [path for folder in ("modules/ui", "providers/native") for path in (root / folder).rglob("*")
             if path.suffix in (".cpp", ".hpp") and (folder == "modules/ui" or "panel" in path.parts)]
    assert len(files) > 40, "The desktop sources moved"
    found = [line for path in files
             for line in problems(path.relative_to(root).as_posix(), path.read_text(encoding="utf-8"))]
    if found:
        sys.exit("\n".join(found))
    print(f"Checked the text of {len(files)} desktop sources")


if __name__ == "__main__":
    main()
