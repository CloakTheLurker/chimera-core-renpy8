#!/usr/bin/env python3
"""Regenerates chimera_inputs.h and input-names.h from waterbox.config.

waterbox.config's input.buttons list is the single source of the 107-button
keyboard/mouse table; run this after changing it. The order of both generated
headers is the config's order.
"""
import json, os

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
with open(os.path.join(root, 'waterbox', 'waterbox.config'), encoding='utf-8') as f:
    cfg = json.load(f)
buttons = cfg['input']['buttons']
assert len(buttons) == 107, len(buttons)

keymap = {
 'Escape': ('ESCAPE', 0, 0), 'F1': ('F1', 0, 0), 'F2': ('F2', 0, 0),
 'F3': ('F3', 0, 0), 'F4': ('F4', 0, 0), 'F5': ('F5', 0, 0), 'F6': ('F6', 0, 0),
 'F7': ('F7', 0, 0), 'F8': ('F8', 0, 0), 'F9': ('F9', 0, 0), 'F10': ('F10', 0, 0),
 'F11': ('F11', 0, 0), 'F12': ('F12', 0, 0), 'Scroll Lock': ('SCROLLLOCK', 0, 0),
 'Pause': ('PAUSE', 0, 0), 'Backquote': ('GRAVE', ord('`'), ord('~')),
 '1': ('1', ord('1'), ord('!')), '2': ('2', ord('2'), ord('@')), '3': ('3', ord('3'), ord('#')),
 '4': ('4', ord('4'), ord('$')), '5': ('5', ord('5'), ord('%')), '6': ('6', ord('6'), ord('^')),
 '7': ('7', ord('7'), ord('&')), '8': ('8', ord('8'), ord('*')), '9': ('9', ord('9'), ord('(')),
 '0': ('0', ord('0'), ord(')')), 'Minus': ('MINUS', ord('-'), ord('_')),
 'Equals': ('EQUALS', ord('='), ord('+')), 'Backspace': ('BACKSPACE', 0, 0),
 'Tab': ('TAB', 0, 0), 'Q': ('Q', ord('q'), ord('Q')), 'W': ('W', ord('w'), ord('W')),
 'E': ('E', ord('e'), ord('E')), 'R': ('R', ord('r'), ord('R')), 'T': ('T', ord('t'), ord('T')),
 'Y': ('Y', ord('y'), ord('Y')), 'U': ('U', ord('u'), ord('U')), 'I': ('I', ord('i'), ord('I')),
 'O': ('O', ord('o'), ord('O')), 'P': ('P', ord('p'), ord('P')),
 'Left Bracket': ('LEFTBRACKET', ord('['), ord('{')), 'Right Bracket': ('RIGHTBRACKET', ord(']'), ord('}')),
 'Backslash': ('BACKSLASH', ord('\\'), ord('|')), 'Caps Lock': ('CAPSLOCK', 0, 0),
 'A': ('A', ord('a'), ord('A')), 'S': ('S', ord('s'), ord('S')), 'D': ('D', ord('d'), ord('D')),
 'F': ('F', ord('f'), ord('F')), 'G': ('G', ord('g'), ord('G')), 'H': ('H', ord('h'), ord('H')),
 'J': ('J', ord('j'), ord('J')), 'K': ('K', ord('k'), ord('K')), 'L': ('L', ord('l'), ord('L')),
 'Semicolon': ('SEMICOLON', ord(';'), ord(':')), 'Quote': ('APOSTROPHE', ord("'"), ord('"')),
 'Enter': ('RETURN', 0, 0), 'Left Shift': ('LSHIFT', 0, 0), 'Z': ('Z', ord('z'), ord('Z')),
 'X': ('X', ord('x'), ord('X')), 'C': ('C', ord('c'), ord('C')), 'V': ('V', ord('v'), ord('V')),
 'B': ('B', ord('b'), ord('B')), 'N': ('N', ord('n'), ord('N')), 'M': ('M', ord('m'), ord('M')),
 'Comma': ('COMMA', ord(','), ord('<')), 'Period': ('PERIOD', ord('.'), ord('>')),
 'Slash': ('SLASH', ord('/'), ord('?')), 'Right Shift': ('RSHIFT', 0, 0),
 'Left Control': ('LCTRL', 0, 0), 'Left Alt': ('LALT', 0, 0), 'Space': ('SPACE', ord(' '), ord(' ')),
 'Right Alt': ('RALT', 0, 0), 'Right Control': ('RCTRL', 0, 0), 'Insert': ('INSERT', 0, 0),
 'Home': ('HOME', 0, 0), 'Page Up': ('PAGEUP', 0, 0), 'Delete': ('DELETE', 0, 0),
 'End': ('END', 0, 0), 'Page Down': ('PAGEDOWN', 0, 0), 'Up': ('UP', 0, 0), 'Left': ('LEFT', 0, 0),
 'Down': ('DOWN', 0, 0), 'Right': ('RIGHT', 0, 0), 'Num Lock': ('NUMLOCKCLEAR', 0, 0),
 'Numpad Divide': ('KP_DIVIDE', ord('/'), ord('/')), 'Numpad Multiply': ('KP_MULTIPLY', ord('*'), ord('*')),
 'Numpad Subtract': ('KP_MINUS', ord('-'), ord('-')), 'Numpad 7': ('KP_7', ord('7'), ord('7')),
 'Numpad 8': ('KP_8', ord('8'), ord('8')), 'Numpad 9': ('KP_9', ord('9'), ord('9')),
 'Numpad Add': ('KP_PLUS', ord('+'), ord('+')), 'Numpad 4': ('KP_4', ord('4'), ord('4')),
 'Numpad 5': ('KP_5', ord('5'), ord('5')), 'Numpad 6': ('KP_6', ord('6'), ord('6')),
 'Numpad 1': ('KP_1', ord('1'), ord('1')), 'Numpad 2': ('KP_2', ord('2'), ord('2')),
 'Numpad 3': ('KP_3', ord('3'), ord('3')), 'Numpad Enter': ('KP_ENTER', 0, 0),
 'Numpad 0': ('KP_0', ord('0'), ord('0')), 'Numpad Decimal': ('KP_PERIOD', ord('.'), ord('.')),
}
mouse = {'Mouse Left Button': 1, 'Mouse Middle Button': 2, 'Mouse Right Button': 3,
         'Mouse Back Button': 4, 'Mouse Forward Button': 5}
wheel = {'Mouse Wheel Up': 1, 'Mouse Wheel Down': -1}

def input_def(b):
    if b in mouse:
        return '{ IN_MOUSE, %d, 0, 0 }' % mouse[b]
    if b in wheel:
        return '{ IN_WHEEL, %d, 0, 0 }' % wheel[b]
    if b.startswith('Key '):
        k = b[4:]
    else:
        assert b.startswith('Numpad '), b
        k = b
    assert k in keymap, b
    sc, lo, up = keymap[k]
    return '{ IN_KEY, SDL_SCANCODE_%s, %d, %d }' % (sc, lo, up)

tokens = [b.replace(' ', '') for b in buttons]
with open(os.path.join(root, 'waterbox', 'input-names.h'), 'w', newline='\n') as f:
    f.write('/* input-names.h - the buttons and axes in waterbox.config\'s order, for the\n'
            ' * test harness: a movie line names what is held by these tokens (the\n'
            ' * config\'s names without spaces). Written from waterbox.config; the gate\n'
            ' * checks the two agree. */\n')
    f.write('static const char *const gate_button_tokens[] = {\n')
    for t in tokens:
        f.write('\t"%s",\n' % t)
    f.write('};\n')
    f.write('#define GATE_BTN_COUNT %d\n' % len(tokens))
    f.write('static const char *const gate_axis_tokens[] = { "mx", "my" };\n')
    f.write('#define GATE_AXIS_COUNT 2\n')
    f.write('static const int gate_axis_neutral[GATE_AXIS_COUNT] = { 32768, 32768 };\n')

with open(os.path.join(root, 'module', 'chimera', 'chimera_inputs.h'), 'w', newline='\n') as f:
    f.write('/* chimera_inputs.h - generated from waterbox.config\'s button order. */\n')
    f.write('#define CHIMERA_INPUT_COUNT %d\n' % len(buttons))
    f.write('static const struct InputDef kInputs[CHIMERA_INPUT_COUNT] = {\n')
    for b in buttons:
        f.write('\t%s, /* %s */\n' % (input_def(b), b))
    f.write('};\n')
print('ok', len(buttons))
