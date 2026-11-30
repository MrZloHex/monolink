package monolink

import (
	"strconv"
	"testing"
)

// StreamNumber must agree with the core: a MORE's number and an END's count
// are accepted by it exactly when the core's stream accepts them.
func TestStreamNumberAgreesWithTheCore(t *testing.T) {
	cases := []string{"", "0", "1", "2", "9", "10", "63", "64", "65", "99", "100", "1000", "99999999999999999999",
		"+1", "-1", "-0", "+0", "01", "001", "00", "1.0", "1e1", " 1", "1 ", "0x1", "٣", "1_0"}
	for _, c := range cases {
		_, ok := StreamNumber(c)
		st := newStreamState()
		ev, err := st.feed([]byte("2:a:S:M:MORE:X:" + c + ":p"))
		// a fresh stream wants 1: a GAP means the number itself was good
		coreMore := err == nil && (ev == "PART:"+c || ev == "VIOLATION:GAP")
		if ok != coreMore {
			t.Errorf("MORE seq %q: StreamNumber %v, core %q %v", c, ok, ev, err)
		}
		st = newStreamState()
		if _, err := st.feed([]byte("2:a:S:M:MORE:X:1:p")); err != nil {
			t.Fatal(err)
		}
		ev, err = st.feed([]byte("2:a:S:M:END:X:" + c))
		coreEnd := err == nil && ev == "END:1"
		if c == "1" && !coreEnd || c != "1" && coreEnd {
			t.Errorf("END count %q: core %q %v", c, ev, err)
		}
		if n, ok := StreamNumber(c); ok && strconv.Itoa(n) != c {
			t.Errorf("%q read as %d", c, n)
		}
	}
	for i := 1; i <= MaxMore; i++ {
		if n, ok := StreamNumber(strconv.Itoa(i)); !ok || n != i {
			t.Errorf("%d refused", i)
		}
	}
}
