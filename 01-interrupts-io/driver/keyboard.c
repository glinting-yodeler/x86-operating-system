#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include <driver/keyboard.h>
#include <utils.h>
#include <interrupts.h>

//! a ring buffer to store input characters 
#define KBD_RING_BUF_SIZE 32

//! private data

static KBD_ENTRY _kbd_ring_buffer[KBD_RING_BUF_SIZE];	// this buffer only stores the valid keycodes
static uint32_t  _kbd_ring_buffer_head = 0; // head of the ring buffer
static uint32_t  _kbd_ring_buffer_tail = 0; // tail of the ring buffer

//! private functions for ring buffer management
static bool 	 _kbd_ring_buffer_full(void);
static bool 	 _kbd_ring_buffer_empty(void);
static void 	 _kbd_ring_buffer_push(KBD_KEYCODE key);
static KBD_ENTRY _kbd_ring_buffer_pop(void);

//! private function prototypes


//! standard keyboard scancode set. array index represents the make code
static const KBD_KEYCODE _kbd_scancode_set[] = {
	KEY_UNKNOWN, KEY_ESCAPE,									// 0x00 - 0x01
	KEY_1, KEY_2, KEY_3, KEY_4, KEY_5,							// 0x02 - 0x06
	KEY_6, KEY_7, KEY_8, KEY_9, KEY_0,							// 0x07 - 0x0b
	KEY_MINUS, KEY_EQUAL, KEY_BACKSPACE, KEY_TAB,				// 0x0c - 0x0f
	KEY_Q, KEY_W, KEY_E, KEY_R, KEY_T,							// 0x10 - 0x14
	KEY_Y, KEY_U, KEY_I, KEY_O, KEY_P,							// 0x15 - 0x19
	KEY_LEFTBRACKET, KEY_RIGHTBRACKET, KEY_RETURN, KEY_LCTRL,   // 0x1a - 0x1d
	KEY_A, KEY_S, KEY_D, KEY_F, KEY_G,							// 0x1e - 0x22
	KEY_H, KEY_J, KEY_K, KEY_L, KEY_SEMICOLON,					// 0x23 - 0x27
	KEY_QUOTE, KEY_GRAVE, KEY_LSHIFT, KEY_BACKSLASH, 			// 0x28 - 0x2b
	KEY_Z, KEY_X, KEY_C, KEY_V, KEY_B, KEY_N, KEY_M,			// 0x2c - 0x32
	KEY_COMMA, KEY_DOT, KEY_SLASH, KEY_RSHIFT,					// 0x33 - 0x36
	KEY_KP_ASTERISK, KEY_RALT, KEY_SPACE, KEY_CAPSLOCK,			// 0x37 - 0x3a
	KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, 					// 0x3b - 0x3f
	KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10,					// 0x40 - 0x44
	KEY_KP_NUMLOCK, KEY_SCROLLLOCK, KEY_HOME,					// 0x45 - 0x47
	KEY_KP_8, KEY_PAGEUP,										// 0x48 - 0x49
	KEY_KP_2, KEY_KP_3, KEY_KP_0, KEY_KP_DECIMAL,				// 0x50 - 0x53
	KEY_UNKNOWN, KEY_UNKNOWN, KEY_UNKNOWN, 						// 0x54 - 0x56
	KEY_F11, KEY_F12											// 0x57 - 0x58
};

#define KBD_SCANCODE_BREAK 0x80 // break code offset

//! check if the keyboard ring buffer is full
bool _kbd_ring_buffer_full (void) {
	return ((_kbd_ring_buffer_head + 1) % KBD_RING_BUF_SIZE) == _kbd_ring_buffer_tail;
}
//! check if the keyboard ring buffer is empty
bool _kbd_ring_buffer_empty (void) {
	return _kbd_ring_buffer_head == _kbd_ring_buffer_tail;
}

//! push a key to the keyboard ring buffer, to be retrieved by higher level functions
void _kbd_ring_buffer_push(KBD_KEYCODE key) {
	if (_kbd_ring_buffer_full()) {
		return; // buffer is full, drop the key
	}
	_kbd_ring_buffer[_kbd_ring_buffer_head].keycode = key; // push the key to the buffer
	_kbd_ring_buffer[_kbd_ring_buffer_head].ascii   = kbd_keycode_to_ascii(key); // store ascii translation
	_kbd_ring_buffer_head = (_kbd_ring_buffer_head + 1) % KBD_RING_BUF_SIZE; // update head
}

//! pop a key from the keyboard ring buffer, to be retrieved by higher level functions
KBD_ENTRY _kbd_ring_buffer_pop (void) {
	if (_kbd_ring_buffer_empty()) {
		return (KBD_ENTRY) {.keycode=KEY_UNKNOWN, .ascii='\0'}; // buffer is empty, return invalid key
	}
	KBD_ENTRY key = _kbd_ring_buffer[_kbd_ring_buffer_tail]; // pop the key from the buffer
	_kbd_ring_buffer_tail = (_kbd_ring_buffer_tail + 1) % KBD_RING_BUF_SIZE; // update tail
	return key;
}

//! translates a keycode to its ascii representation, taking into account the
//! state of the modifier keys (shift, capslock)

//! keyboard state variables
static volatile bool _shift =0;
static volatile bool _ctrl =0;
static volatile bool _alt = 0;
static volatile bool _capslock =0;
static volatile bool _numlock = 1;
static volatile bool _scrolllock=0;

//! interrupt handler for keyboard
static void kbd_interrupt_handler(interrupt_context_t* ctx);

char kbd_keycode_to_ascii (KBD_KEYCODE key) {

	// TODO : start your implementation here
	if (key >= 'a' && key <= 'z') 
	{
		bool upper=(_capslock ^ _shift);
		if (upper) 
		{
			return (char)(key - 'a' + 'A');
		} 
		else 
		{
			return (char)key;
		}
	}

	if (key >= 'A' && key <= 'Z') 
	{
		bool upper=(_capslock ^ _shift);
		if (upper) 
		{
			return (char)key;
		} 
		else 
		{
			return (char)(key - 'A' + 'a');
		}
	}

	if (key == KEY_SPACE || key == KEY_RETURN || key == KEY_BACKSPACE || key == KEY_TAB) 
	{
		return (char)key;
	}

	if (key == KEY_SPACE) 
	{
		return ' ';
	}
	if (key == KEY_BACKSPACE) 
	{
		return '\b';
	}
	if (key == KEY_RETURN) 
	{
		return '\n'; 
	}
	if (key == KEY_TAB) 
	{
		return '\t';
	}

	if (key == KEY_1) 
	{
		if (_shift) 
		{
			return '!';
		} 
		else 
		{
			return '1';
		}
	}

	if (key == KEY_2) 
	{
		if (_shift) 
		{
			return '@';
		}
		else 
		{
			return '2';
		}
	}

	if (key == KEY_3) 
	{
		if (_shift) 
		{
			return '#';
		} 
		else 
		{
			return '3';
		}
	}

	if (key == KEY_4) 
	{
		if (_shift) 
		{
			return '$';
		} 
		else 
		{
			return '4';
		}
	}

	if (key == KEY_5) 
	{
		if (_shift) 
		{
			return '%';
		} 
		else 
		{
			return '5';
		}
	}

	if (key == KEY_6) 
	{
		if (_shift) 
		{
			return '^';
		} 
		else 
		{
			return '6';
		}
	}

	if (key == KEY_7) 
	{
		if (_shift) 
		{
			return '&';
		} 
		else 
		{
			return '7';
		}
	}

	if (key == KEY_8) 
	{
		if (_shift) 
		{
			return '*';
		} 
		else 
		{
			return '8';
		}
	}

	if (key == KEY_9) 
	{
		if (_shift) 
		{
			return '(';
		} 
		else 
		{
			return '9';
		}
	}

	if (key == KEY_0) 
	{
		if (_shift) 
		{
			return ')';
		} 
		else 
		{
			return '0';
		}
	}

	if (key == KEY_MINUS) 
	{
		if (_shift) 
		{
			return '_';
		} 
		else 
		{
			return '-';
		}
	}

	if (key == KEY_EQUAL) 
	{
		if (_shift) 
		{
			return '+';
		} 
		else 
		{
			return '=';
		}
	}

	if (key == KEY_LEFTBRACKET) 
	{
		if (_shift) 
		{
			return '{';
		} 
		else 
		{
			return '[';
		}
	}

	if (key == KEY_RIGHTBRACKET) 
	{
		if (_shift) 
		{
			return '}';
		} 
		else 
		{
			return ']';
		}
	}

	if (key == KEY_BACKSLASH) 
	{
		if (_shift) 
		{
			return '|';
		} 
		else {
			return '\\';
		}
	}

	if (key == KEY_SEMICOLON) 
	{
		if (_shift) 
		{
			return ':';
		} 
		else 
		{
			return ';';
		}
	}

	if (key == KEY_QUOTE) 
	{
		if (_shift) 
		{
			return '\"';
		} 
		else 
		{
			return '\'';
		}
	}

	if (key == KEY_COMMA) 
	{
		if (_shift) 
		{
			return '<';
		} 
		else 
		{
			return ',';
		}
	}

	if (key == KEY_DOT) 
	{
		if (_shift) 
		{
			return '>';
		} 
		else 
		{
			return '.';
		}
	}

	if (key == KEY_SLASH) 
	{
		if (_shift) 
		{
			return '?';
		} 
		else 
		{
			return '/';
		}
	}

	if (key == KEY_GRAVE) 
	{
		if (_shift) 
		{
			return '~';
		} 
		else 
		{
			return '`';
		}
	}

	return 0;

}


void kbd_init(void) {
	register_interrupt_handler(IRQ1_KEYBOARD, (interrupt_service_t)kbd_interrupt_handler);
}

KBD_ENTRY kbd_getlastkey_buf(void) 
{
	return _kbd_ring_buffer_pop();
}

bool kbd_get_shift(void) { return _shift; }
bool kbd_get_ctrl(void) { return _ctrl; }
bool kbd_get_alt(void) { return _alt; }
bool kbd_get_capslock(void) { return _capslock; }
bool kbd_get_numlock(void) { return _numlock; }
bool kbd_get_scrolllock(void) { return _scrolllock; }


static void kbd_interrupt_handler(interrupt_context_t* ctx) 
{
    (void)ctx; 

    uint8_t status = inb(KBD_CTRL_STATUS_REG);
    if ((status & KBD_CTRL_OUTBUF) == 0) return;

    uint8_t scancode = inb(KBD_ENC_INPUT_BUF);

    bool is_break = (scancode & KBD_SCANCODE_BREAK) != 0;
    uint8_t make_code = scancode & ~KBD_SCANCODE_BREAK;

    KBD_KEYCODE keycode = KEY_UNKNOWN;
    if (make_code < sizeof(_kbd_scancode_set) / sizeof(_kbd_scancode_set[0])) 
    {
        keycode = _kbd_scancode_set[make_code];
    }

    if (!is_break) 
    {
        if (keycode == KEY_LSHIFT || keycode == KEY_RSHIFT) 
        {
            _shift = true;
        } 
        else if (keycode == KEY_LCTRL || keycode == KEY_RCTRL) 
        {
            _ctrl = true;
        } 
        else if (keycode == KEY_LALT || keycode == KEY_RALT) 
        {
            _alt = true;
        } 
        else if (keycode == KEY_CAPSLOCK) 
        {
            _capslock = !_capslock;  
            _kbd_ring_buffer_push(keycode);
        } 
        else if (keycode == KEY_KP_NUMLOCK) 
        {
            _numlock = !_numlock;
        } 
        else if (keycode == KEY_SCROLLLOCK) 
        {
            _scrolllock = !_scrolllock;
        } 
        else 
        {
            if (keycode != KEY_UNKNOWN) 
            {
                char a = kbd_keycode_to_ascii(keycode);
                if (a != 0)
                {
                    _kbd_ring_buffer_push(keycode);
                }
            }
        }
    } 
    else 
    {
        if (keycode == KEY_LSHIFT || keycode == KEY_RSHIFT) 
        {
            _shift = false;
        } 
        else if (keycode == KEY_LCTRL || keycode == KEY_RCTRL) 
        {
            _ctrl = false;
        } 
        else if (keycode == KEY_LALT || keycode == KEY_RALT) 
        {
            _alt = false;
        } 
        else 
        {
            // do nothing
        }
    }
}