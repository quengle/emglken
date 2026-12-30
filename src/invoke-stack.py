#!/usr/bin/env python3
"""emscripten's invoke_* wrappers (longjmp, c++ exceptions) note the stack pointer when they're called and put it
back when something is thrown through them. an asyncify rewind calls them again, with the stack pointer still where
the engine waited: a throw after that restores the deep one, and a loop that catches it (an interpreter's turn loop)
loses that much stack each time, until the stack runs into the engine's data. so a rewound wrapper gets back the one
it was first called with: unwinding leaves the wrappers innermost first, rewinding enters them outermost first.
  invoke-stack.py <engine>.js   edits it in place"""
import re
import sys

path = sys.argv[1]
text = open(path).read()
if 'invokeStacks' in text:
    sys.exit(0)
total = len(re.findall(r'^function invoke_\w+\(', text, re.M))
if not total:
    sys.exit(0)
pattern = re.compile(r'^(function invoke_\w+\([^)]*\) \{\n  var sp = )stackSave\(\)(;\n  try \{\n.*?\n  \} catch ?\(e\) \{\n.*?\n  \})\n\}', re.M | re.S)
text, done = pattern.subn(r'\1invokeStackSave()\2 finally {\n    if (Asyncify.state === Asyncify.State.Unwinding) invokeStacks.push(sp);\n  }\n}', text)
if done != total:
    sys.exit(f'{path}: {total} invoke wrappers, {done} edited: emscripten writes them differently now')
helper = '''var invokeStacks = [];
function invokeStackSave() {
  return Asyncify.state === Asyncify.State.Rewinding ? invokeStacks.pop() : stackSave();
}

'''
at = re.search(r'^function invoke_\w+\(', text, re.M).start()
open(path, 'w').write(text[:at] + helper + text[at:])
print(f'{path}: {done} invoke wrappers')
