package ipod

import "unicode/utf8"

// maxStringLen bounds the strings we send. Accessories commonly have small
// receive buffers and every one of them truncates for display anyway.
const maxStringLen = 250

func BoolToByte(b bool) byte {
	if b {
		return 0x01
	}
	return 0x00
}

func ByteToBool(b byte) bool {
	return b == 0x01
}

// StringToBytes converts a string to a null-terminated byte slice
func StringToBytes(s string) []byte {
	b := make([]byte, 0, len(s)+1)
	for _, r := range s {
		if r == 0 {
			continue // would end the string early
		}
		if len(b)+utf8.RuneLen(r) > maxStringLen {
			break
		}
		b = utf8.AppendRune(b, r)
	}
	return append(b, 0x00)
}
