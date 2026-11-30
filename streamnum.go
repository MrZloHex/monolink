package monolink

// StreamNumber reads the sequence number of a MORE, or the count of an END,
// by the core's rule (SPEC section 12): digits only, no sign, no leading
// zero, and 1..MaxMore. A client that joins streams itself (monoview's
// HubSend answers arrive as the frames they are) must use this and not a
// general integer parser, which accepts "+1", "-0" and "01" and so reads a
// stream the core refuses (monolink-1.0-security-review-2, Low 3).
func StreamNumber(s string) (int, bool) {
	if s == "" || (len(s) > 1 && s[0] == '0') {
		return 0, false
	}
	n := 0
	for i := 0; i < len(s); i++ {
		if s[i] < '0' || s[i] > '9' {
			return 0, false
		}
		if n < 1000 {
			n = n*10 + int(s[i]-'0')
		}
	}
	if n < 1 || n > MaxMore {
		return 0, false
	}
	return n, true
}
