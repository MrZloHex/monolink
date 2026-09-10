package monolink

import (
	"encoding/json"
	"os"
	"reflect"
	"testing"
)

// The conformance table is the contract between every implementation of
// the wire: this Go codec, the C one in ukaz, and monoweb's TypeScript. A
// case goes into testdata/conformance.json before a codec changes, never
// after.

type conformance struct {
	Escape []struct {
		Text string `json:"text"`
		Wire string `json:"wire"`
	} `json:"escape"`
	UnescapeErrors []struct {
		Wire string `json:"wire"`
	} `json:"unescape_errors"`
	UnescapeLenient []struct {
		Wire string `json:"wire"`
		Text string `json:"text"`
	} `json:"unescape_lenient"`
	Record []struct {
		Parts  []string `json:"parts"`
		Joined string   `json:"joined"`
		Wire   string   `json:"wire"`
	} `json:"record"`
	RecordErrors []struct {
		Joined string `json:"joined"`
	} `json:"record_errors"`
	Address []struct {
		Addr   string `json:"addr"`
		OK     bool   `json:"ok"`
		Bubble string `json:"bubble"`
		Node   string `json:"node"`
		Actor  string `json:"actor"`
	} `json:"address"`
	Parse  []frameCase `json:"parse"`
	Encode []frameCase `json:"encode"`
}

type frameCase struct {
	Name    string   `json:"name"`
	Wire    string   `json:"wire"`
	OK      *bool    `json:"ok"`
	Version int      `json:"version"`
	ID      string   `json:"id"`
	From    string   `json:"from"`
	To      string   `json:"to"`
	Verb    string   `json:"verb"`
	Noun    string   `json:"noun"`
	Args    []string `json:"args"`
}

func (c frameCase) ok() bool { return c.OK == nil || *c.OK }

func (c frameCase) message() Message {
	return Message{Version: c.Version, ID: c.ID, From: c.From, To: c.To,
		Verb: c.Verb, Noun: c.Noun, Args: c.Args}
}

func loadConformance(t *testing.T) conformance {
	t.Helper()
	b, err := os.ReadFile("testdata/conformance.json")
	if err != nil {
		t.Fatal(err)
	}
	var c conformance
	if err := json.Unmarshal(b, &c); err != nil {
		t.Fatal(err)
	}
	return c
}

func sameArgs(a, b []string) bool {
	if len(a) == 0 && len(b) == 0 {
		return true
	}
	return reflect.DeepEqual(a, b)
}

func TestConformanceEscape(t *testing.T) {
	c := loadConformance(t)
	for _, e := range c.Escape {
		if got := Escape(e.Text); got != e.Wire {
			t.Errorf("Escape(%q) = %q, want %q", e.Text, got, e.Wire)
		}
		if got, err := Unescape(e.Wire); err != nil || got != e.Text {
			t.Errorf("Unescape(%q) = %q, %v; want %q", e.Wire, got, err, e.Text)
		}
	}
	for _, e := range c.UnescapeErrors {
		if got, err := Unescape(e.Wire); err == nil {
			t.Errorf("Unescape(%q) = %q, want an error", e.Wire, got)
		}
	}
	for _, e := range c.UnescapeLenient {
		if got, err := Unescape(e.Wire); err != nil || got != e.Text {
			t.Errorf("Unescape(%q) = %q, %v; want %q", e.Wire, got, err, e.Text)
		}
	}
}

func TestConformanceRecord(t *testing.T) {
	c := loadConformance(t)
	for _, r := range c.Record {
		if got := Record(r.Parts...); got != r.Joined {
			t.Errorf("Record(%q) = %q, want %q", r.Parts, got, r.Joined)
		}
		if got := Escape(r.Joined); got != r.Wire {
			t.Errorf("field layer of %q = %q, want %q", r.Joined, got, r.Wire)
		}
		if got, err := SplitRecord(r.Joined); err != nil || !reflect.DeepEqual(got, r.Parts) {
			t.Errorf("SplitRecord(%q) = %q, %v; want %q", r.Joined, got, err, r.Parts)
		}
	}
	for _, r := range c.RecordErrors {
		if got, err := SplitRecord(r.Joined); err == nil {
			t.Errorf("SplitRecord(%q) = %q, want an error", r.Joined, got)
		}
	}
}

func TestConformanceAddress(t *testing.T) {
	c := loadConformance(t)
	for _, a := range c.Address {
		got, err := ParseAddress(a.Addr)
		if !a.OK {
			if err == nil {
				t.Errorf("ParseAddress(%q) = %+v, want an error", a.Addr, got)
			}
			continue
		}
		want := Address{Bubble: a.Bubble, Node: a.Node, Actor: a.Actor}
		if err != nil || got != want {
			t.Errorf("ParseAddress(%q) = %+v, %v; want %+v", a.Addr, got, err, want)
		}
		if s := got.String(); s != a.Addr {
			t.Errorf("Address(%q).String() = %q", a.Addr, s)
		}
	}
}

func TestConformanceParse(t *testing.T) {
	c := loadConformance(t)
	for _, f := range c.Parse {
		t.Run(f.Name, func(t *testing.T) {
			got, err := Parse(f.Wire)
			if !f.ok() {
				if err == nil {
					t.Fatalf("Parse(%q) = %+v, want an error", f.Wire, got)
				}
				return
			}
			if err != nil {
				t.Fatalf("Parse(%q): %v", f.Wire, err)
			}
			want := f.message()
			if got.Version != want.Version || got.ID != want.ID || got.From != want.From ||
				got.To != want.To || got.Verb != want.Verb || got.Noun != want.Noun ||
				!sameArgs(got.Args, want.Args) {
				t.Fatalf("Parse(%q)\n got  %+v\n want %+v", f.Wire, got, want)
			}
			// Every frame that parses must marshal back to itself, except
			// lenient input, which is normalised.
			if back, err := got.Marshal(); err != nil || back != f.Wire {
				t.Errorf("round trip of %q = %q, %v", f.Wire, back, err)
			}
		})
	}
}

func TestConformanceEncode(t *testing.T) {
	c := loadConformance(t)
	for _, f := range c.Encode {
		t.Run(f.Name, func(t *testing.T) {
			got, err := f.message().Marshal()
			if !f.ok() {
				if err == nil {
					t.Fatalf("Marshal = %q, want an error", got)
				}
				return
			}
			if err != nil || got != f.Wire {
				t.Fatalf("Marshal = %q, %v; want %q", got, err, f.Wire)
			}
		})
	}
}
