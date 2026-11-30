package monolink

import (
	"bytes"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"time"
)

// Fuzzing across the cgo boundary. Run one at a time:
//
//	go test -run '^$' -fuzz '^FuzzParse$' -fuzztime 5m .
//
// The seeds are the conformance table and the C core's libFuzzer corpus
// (testdata/fuzz/<target>/), so the two engines feed each other.

func corpus(dir string, limit int) [][]byte {
	files, _ := filepath.Glob(filepath.Join("testdata", "fuzz", dir, "*"))
	var out [][]byte
	for _, f := range files {
		if len(out) >= limit {
			break
		}
		if b, err := os.ReadFile(f); err == nil && len(b) < 6000 {
			out = append(out, b)
		}
	}
	return out
}

func FuzzParse(f *testing.F) {
	c := loadConformance(f)
	for _, sect := range [][]frameCase{c.Parse, c.ParseLenient} {
		for _, fc := range sect {
			f.Add([]byte(fc.wireText()), uint16(fc.MaxFrame), fc.Line)
		}
	}
	for _, b := range corpus("frame", 150) {
		f.Add(b, uint16(0), false)
		f.Add(b, uint16(512), true)
	}
	f.Fuzz(func(t *testing.T, data []byte, max uint16, line bool) {
		o := ParseOptions{MaxFrame: int(max), Line: line}
		m, err := ParseWith(string(data), o)
		if err != nil {
			if m.ID != "" || m.Args != nil || StatusOf(err) == "" {
				t.Fatalf("a refused frame left %+v / status %q", m, StatusOf(err))
			}
			return
		}
		if m.Raw != string(data) || m.Version != V2 || len(data) > frameLimit(o.MaxFrame) {
			t.Fatalf("accepted %q under %+v", data, o)
		}
		if len(m.Args) > MaxArgs {
			t.Fatalf("%d args", len(m.Args))
		}
		// what parsed builds again, canonically, and parses to the same message
		wire, err := m.MarshalWith(o)
		if err != nil {
			t.Fatalf("parsed %q but cannot build it: %v", data, err)
		}
		back, err := ParseWith(wire, o)
		if err != nil {
			t.Fatalf("built %q does not parse: %v", wire, err)
		}
		back.Raw, m.Raw = "", ""
		if !sameMessage(back, m) {
			t.Fatalf("round trip changed %#v into %#v", m, back)
		}
		if len(wire) > len(data) && !bytes.Contains(data, []byte("%")) {
			t.Fatalf("canonical form grew: %q -> %q", data, wire)
		}
	})
}

func sameMessage(a, b Message) bool {
	return a.ID == b.ID && a.From == b.From && a.To == b.To && a.Verb == b.Verb && a.Noun == b.Noun &&
		(len(a.Args) == 0 && len(b.Args) == 0 || slices.Equal(a.Args, b.Args))
}

func FuzzBuild(f *testing.F) {
	f.Add("a1", "A", "B", "OK", "X", "arg", "é:%|", uint16(0))
	f.Add("", "", "", "", "", "", "", uint16(5000))
	f.Fuzz(func(t *testing.T, id, from, to, verb, noun, a1, a2 string, max uint16) {
		m := Message{ID: id, From: from, To: to, Verb: verb, Noun: noun, Args: []string{a1, a2}}
		o := ParseOptions{MaxFrame: int(max)}
		wire, err := m.MarshalWith(o)
		if err != nil {
			if StatusOf(err) == "" {
				t.Fatalf("an error without a status: %v", err)
			}
			return
		}
		if len(wire) > frameLimit(o.MaxFrame) {
			t.Fatalf("built %d bytes over a limit of %d", len(wire), frameLimit(o.MaxFrame))
		}
		back, err := ParseWith(wire, o)
		if err != nil || !sameMessage(back, m) {
			t.Fatalf("built %q parses to %#v, %v; want %#v", wire, back, err, m)
		}
	})
}

func FuzzEscape(f *testing.F) {
	for _, e := range loadConformance(f).Escape {
		f.Add(e.Text, e.Wire)
	}
	for _, b := range corpus("record", 100) {
		f.Add(string(b), string(b))
	}
	f.Fuzz(func(t *testing.T, text, wire string) {
		// escape is reversible, and its output has no field separator
		e := Escape(text)
		if strings.Contains(e, ":") {
			t.Fatalf("Escape(%q) = %q holds a colon", text, e)
		}
		if back, err := Unescape(e); err != nil || back != text {
			t.Fatalf("Unescape(Escape(%q)) = %q, %v", text, back, err)
		}
		// anything that unescapes escapes back to something that unescapes the same
		if got, err := Unescape(wire); err == nil {
			if again, err := Unescape(Escape(got)); err != nil || again != got {
				t.Fatalf("%q -> %q -> %q, %v", wire, got, again, err)
			}
		} else if StatusOf(err) != "E_ESCAPE" {
			t.Fatalf("Unescape(%q): %v", wire, err)
		}
		// records: any parts survive the two layers
		parts := strings.Split(text, "|")
		joined := Record(parts...)
		back, err := SplitRecord(joined)
		if err != nil || !slices.Equal(back, parts) {
			t.Fatalf("Record %q -> %q -> %q, %v", parts, joined, back, err)
		}
		if got, err := Unescape(Escape(joined)); err != nil || got != joined {
			t.Fatalf("record through the field layer: %q %v", got, err)
		}
		if parts, err := SplitRecord(wire); err == nil {
			if again, err := SplitRecord(Record(parts...)); err != nil || !slices.Equal(again, parts) {
				t.Fatalf("SplitRecord(%q) = %q does not re-join", wire, parts)
			}
		}
	})
}

func FuzzType(f *testing.F) {
	for _, v := range loadConformance(f).Values {
		f.Add(v.Kind, v.Params, v.Value)
	}
	for _, b := range corpus("value", 100) {
		f.Add("time", "", string(b))
		f.Add("dur", "", string(b))
		f.Add("int", "-5|5", string(b))
		f.Add("enum", "a|B|c%7Cd", string(b))
	}
	f.Fuzz(func(t *testing.T, kind, params, value string) {
		ty, err := ParseType(kind, params)
		if err != nil {
			if StatusOf(err) == "" {
				t.Fatalf("an error without a status: %v", err)
			}
			return
		}
		// a type the core accepts describes itself in REG and is read back the same
		if back, err := ParseType(ty.Kind, ty.Params()); err != nil || back.Kind != ty.Kind || back.Min != ty.Min ||
			back.Max != ty.Max || back.MaxLen != ty.MaxLen || !slices.Equal(back.Values, ty.Values) {
			t.Fatalf("type %+v -> %q -> %+v, %v", ty, ty.Params(), back, err)
		}
		got, err := ty.Check(value)
		if err != nil {
			if StatusOf(err) != "E_TYPE" || (ty.Kind != KindInt && len(value) > 8 && strings.Contains(err.Error(), value)) {
				t.Fatalf("Check(%q): %v", value, err)
			}
			return
		}
		if again, err := ty.Check(got); err != nil || again != got {
			t.Fatalf("%s: %q -> %q is not a fixed point: %q, %v", ty.Kind, value, got, again, err)
		}
		if ty.Kind == KindStr {
			for i := 0; i < len(got); i++ {
				if got[i] < 0x20 || got[i] == 0x7f {
					t.Fatalf("a str with a control byte passed: %q", got)
				}
			}
		}
	})
}

// FuzzStream feeds the core's stream rules, directly and through the request
// table, frames made from the fuzz bytes: each line is a verb chosen by its first
// byte and the rest split into arguments at commas.
func FuzzStream(f *testing.F) {
	f.Add([]byte("m1,a\nm2,b\ne3"))
	f.Add([]byte("m1\nm3\ne2"))
	f.Add([]byte("o\no"))
	f.Add([]byte("m1\ne1\nm2"))
	f.Add([]byte("m64\nm65"))
	for _, b := range corpus("stream", 100) {
		f.Add(b)
	}
	f.Fuzz(func(t *testing.T, data []byte) {
		verbs := []string{"MORE", "END", "OK", "ERR"}
		st := newStreamState()
		tab, err := newReqTable("ME", 4)
		if err != nil {
			t.Fatal(err)
		}
		defer tab.close()
		if _, err := tab.openID("a1", "SRV", time.Hour, 0); err != nil {
			t.Fatal(err)
		}
		voidSeen, finished := false, false
		lastSeq := 0
		for i, line := range bytes.Split(data, []byte("\n")) {
			if len(line) == 0 || i > 200 {
				continue
			}
			verb := verbs[int(line[0])%4]
			var args []string
			for _, a := range strings.Split(string(line[1:]), ",") {
				args = append(args, a)
			}
			noun := "X"
			if len(args) > 0 && len(args[0]) > 0 && args[0][0] == 'n' {
				noun = "Y"
			}
			if verb == "ERR" {
				noun = "BUSY"
			}
			raw := []byte(wire("a1", "SRV", "ME", verb, noun, args...))
			out, err := st.feed(raw)
			if err != nil {
				continue // not even a frame
			}
			r := tab.feed(raw)
			switch {
			case strings.HasPrefix(out, "VIOLATION"):
				if voidSeen {
					// sticky: the first violation stays; later frames are suppressed by the table
					if r.kind != matchSuppress {
						t.Fatalf("after a void stream the table gave %d", r.kind)
					}
				} else if finished {
					if r.kind != matchSuppress {
						t.Fatalf("after the end the table gave %d", r.kind)
					}
				} else if r.kind != matchVoid {
					t.Fatalf("stream says %s, the table kind %d", out, r.kind)
				}
				voidSeen = true
			case out == "SINGLE" || out == "ERROR" || strings.HasPrefix(out, "END:"):
				if r.kind != matchDone || voidSeen || finished {
					t.Fatalf("stream says %s, the table %d (void %v finished %v)", out, r.kind, voidSeen, finished)
				}
				finished = true
			case strings.HasPrefix(out, "PART:"):
				if r.kind != matchProgress || voidSeen || finished {
					t.Fatalf("stream says %s, the table %d", out, r.kind)
				}
				var n int
				for _, ch := range out[5:] {
					n = n*10 + int(ch-'0')
				}
				if n != lastSeq+1 || n > MaxMore {
					t.Fatalf("part %d after %d", n, lastSeq)
				}
				lastSeq = n
			}
		}
	})
}

func FuzzReg(f *testing.F) {
	for _, r := range loadConformance(f).Reg {
		f.Add(r.Wire)
	}
	for _, b := range corpus("reg", 100) {
		f.Add(string(b))
	}
	f.Fuzz(func(t *testing.T, raw string) {
		r, err := ParseReg(raw)
		if err != nil {
			return
		}
		switch r.Kind {
		case RegNode:
			if r.MaxFrame < MinFrameDecl || r.MaxFrame > MaxFrame || r.Class > ClassPanel || (r.Class == ClassLeaf && r.MaxFrame > MaxFrameLeaf) {
				t.Fatalf("a bad node was accepted: %+v", r)
			}
		case RegProp, RegAct:
			if _, err := ParseType(r.Type.Kind, r.Type.Params()); err != nil {
				t.Fatalf("a type that does not read back: %+v", r.Type)
			}
		default:
			t.Fatalf("kind %d", r.Kind)
		}
	})
}
