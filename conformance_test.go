package monolink

import (
	"encoding/hex"
	"encoding/json"
	"fmt"
	"os"
	"reflect"
	"strings"
	"testing"
	"time"
)

// The conformance table (format 2) is the contract of every implementation of
// the wire. Add a case before changing a codec, never after. Each section of
// the table is run here against the Go binding, which stands on the C core.

type conformance struct {
	Format int `json:"format"`
	Limits map[string]uint32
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
	Parse        []frameCase `json:"parse"`
	ParseGen     []frameCase `json:"parse_gen"`
	ParseLenient []frameCase `json:"parse_lenient"`
	ParseBytes   []frameCase `json:"parse_bytes"`
	Encode       []frameCase `json:"encode"`
	EncodeGen    []frameCase `json:"encode_gen"`
	Stream       []struct {
		Name     string   `json:"name"`
		Frames   []string `json:"frames"`
		Outcomes []string `json:"outcomes"`
	} `json:"stream"`
	Values []struct {
		Kind     string `json:"kind"`
		Params   string `json:"params"`
		Value    string `json:"value"`
		OK       *bool  `json:"ok"`
		Canon    string `json:"canon"`
		ParamsOK *bool  `json:"params_ok"`
	} `json:"values"`
	Reg []regCase `json:"reg"`
}

type genArg struct {
	Fill string `json:"fill"`
	N    int    `json:"n"`
}

type frameCase struct {
	Name     string   `json:"name"`
	Wire     string   `json:"wire"`
	WireHex  string   `json:"wire_hex"` // the whole frame in hex, for bytes JSON text cannot hold
	OK       *bool    `json:"ok"`
	Error    string   `json:"error"`
	Version  int      `json:"version"`
	ID       string   `json:"id"`
	From     string   `json:"from"`
	To       string   `json:"to"`
	Verb     string   `json:"verb"`
	Noun     string   `json:"noun"`
	Args     []string `json:"args"`
	MaxFrame int      `json:"max_frame"`
	Line     bool     `json:"line"`
	Lenient  bool     `json:"lenient"`
	// generated cases
	Head    string   `json:"head"`
	Fill    string   `json:"fill"`
	N       int      `json:"n"`
	Tail    string   `json:"tail"`
	ArgLens []int    `json:"arg_lens"`
	ArgsGen []genArg `json:"args_gen"`
	WireLen int      `json:"wire_len"`
}

func (c frameCase) ok() bool { return c.OK == nil || *c.OK }

func (c frameCase) opts() ParseOptions { return ParseOptions{MaxFrame: c.MaxFrame, Line: c.Line} }

func (c frameCase) message() Message {
	return Message{Version: c.Version, ID: c.ID, From: c.From, To: c.To,
		Verb: c.Verb, Noun: c.Noun, Args: c.Args}
}

type regCase struct {
	Name     string `json:"name"`
	Wire     string `json:"wire"`
	OK       *bool  `json:"ok"`
	Error    string `json:"error"`
	Class    *int   `json:"class"`
	Product  *string
	Version  *string
	MaxFrame *int    `json:"max_frame"`
	RegName  *string `json:"reg_name"`
	Desc     *string `json:"desc"`
	Type     *string `json:"type"`
	Writable *bool   `json:"writable"`
	Confirm  *bool   `json:"confirm"`
	IntMin   *int64  `json:"int_min"`
	IntMax   *int64  `json:"int_max"`
}

func loadConformance(t testing.TB) conformance {
	t.Helper()
	b, err := os.ReadFile("testdata/conformance.json")
	if err != nil {
		t.Fatal(err)
	}
	var c conformance
	if err := json.Unmarshal(b, &c); err != nil {
		t.Fatal(err)
	}
	var raw struct {
		Limits map[string]uint32 `json:"limits"`
	}
	if err := json.Unmarshal(b, &raw); err != nil {
		t.Fatal(err)
	}
	c.Limits = raw.Limits
	if c.Format != 2 {
		t.Fatalf("conformance format %d, want 2", c.Format)
	}
	return c
}

func sameArgs(a, b []string) bool {
	if len(a) == 0 && len(b) == 0 {
		return true
	}
	return reflect.DeepEqual(a, b)
}

func TestConformanceLimits(t *testing.T) {
	c := loadConformance(t)
	if _, ok := c.Limits["max_field"]; ok {
		t.Error("the table still has a per-field limit")
	}
	goLimits := map[string]uint32{
		"max_frame": MaxFrame, "max_frame_leaf": MaxFrameLeaf, "min_frame_declared": MinFrameDecl,
		"max_args": MaxArgs, "max_address": MaxAddress, "max_node": MaxNode, "max_id": MaxID,
		"max_verb": MaxVerb, "max_noun": MaxNoun, "max_more": MaxMore,
	}
	for k, want := range c.Limits {
		if got, ok := goLimits[k]; !ok || got != want {
			t.Errorf("limit %s: Go has %d (%v), table says %d", k, got, ok, want)
		}
	}
	// and the constants are what the C core was compiled with
	core := coreLimits()
	for k, want := range map[string]uint32{
		"max_frame": MaxFrame, "max_frame_leaf": MaxFrameLeaf, "min_frame_decl": MinFrameDecl,
		"max_args": MaxArgs, "max_address": MaxAddress, "max_node": MaxNode, "max_id": MaxID,
		"max_verb": MaxVerb, "max_noun": MaxNoun, "max_more": MaxMore, "default_window": DefaultWindow,
	} {
		if core[k] != want {
			t.Errorf("limit %s: Go has %d, the core %d", k, want, core[k])
		}
	}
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
		got, err := Unescape(e.Wire)
		if err == nil {
			t.Errorf("Unescape(%q) = %q, want an error", e.Wire, got)
		} else if StatusOf(err) != "E_ESCAPE" {
			t.Errorf("Unescape(%q): %v, want E_ESCAPE", e.Wire, err)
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

func (c frameCase) wireText() string {
	if c.WireHex != "" {
		b, err := hex.DecodeString(c.WireHex)
		if err != nil {
			panic(err)
		}
		return string(b)
	}
	if c.Head != "" || c.Tail != "" || c.Fill != "" {
		return c.Head + strings.Repeat(c.Fill, c.N) + c.Tail
	}
	return c.Wire
}

func checkParse(t *testing.T, f frameCase) {
	wire := f.wireText()
	got, err := ParseWith(wire, f.opts())
	if !f.ok() {
		if err == nil {
			t.Fatalf("Parse(%.60q) = %+v, want an error", wire, got)
		}
		if f.Error != "" && StatusOf(err) != f.Error {
			t.Fatalf("Parse(%.60q): %v, want %s", wire, err, f.Error)
		}
		return
	}
	if err != nil {
		t.Fatalf("Parse(%.60q): %v", wire, err)
	}
	for _, h := range []struct{ name, got, want string }{
		{"id", got.ID, f.ID}, {"from", got.From, f.From}, {"to", got.To, f.To},
		{"verb", got.Verb, f.Verb}, {"noun", got.Noun, f.Noun},
	} {
		if h.want != "" && h.got != h.want { // a header field is never empty, so empty is "not stated"
			t.Fatalf("Parse(%.60q): %s is %q, want %q", wire, h.name, h.got, h.want)
		}
	}
	if got.Version != V2 {
		t.Fatalf("version %d", got.Version)
	}
	if f.Args != nil && !sameArgs(got.Args, f.Args) {
		t.Fatalf("Parse(%.60q) args %q, want %q", wire, got.Args, f.Args)
	}
	if f.ArgLens != nil {
		if len(got.Args) != len(f.ArgLens) {
			t.Fatalf("%d arguments, want %d", len(got.Args), len(f.ArgLens))
		}
		for i, n := range f.ArgLens {
			if len(got.Args[i]) != n {
				t.Fatalf("argument %d is %d bytes, want %d", i, len(got.Args[i]), n)
			}
		}
	}
	if got.Raw != wire {
		t.Errorf("Raw differs from the frame received")
	}
	if !f.Lenient {
		// a canonical frame builds back to the same bytes
		if back, err := got.MarshalWith(f.opts()); err != nil || back != wire {
			t.Errorf("round trip of %.60q = %.60q, %v", wire, back, err)
		}
	}
}

func TestConformanceParse(t *testing.T) {
	c := loadConformance(t)
	if len(c.Parse) == 0 || len(c.ParseGen) == 0 || len(c.ParseLenient) == 0 {
		t.Fatal("the table has no parse, parse_gen or parse_lenient section")
	}
	if len(c.ParseBytes) == 0 {
		t.Fatal("the table has no parse_bytes section")
	}
	for _, sect := range [][]frameCase{c.Parse, c.ParseGen, c.ParseLenient, c.ParseBytes} {
		for _, f := range sect {
			t.Run(f.Name, func(t *testing.T) { checkParse(t, f) })
		}
	}
}

func TestConformanceEncode(t *testing.T) {
	c := loadConformance(t)
	if len(c.Encode) == 0 || len(c.EncodeGen) == 0 {
		t.Fatal("the table has no encode or encode_gen section")
	}
	for _, f := range c.Encode {
		t.Run(f.Name, func(t *testing.T) {
			m := f.message()
			if f.Version == 1 {
				if f.ok() {
					t.Fatal("the table encodes v1")
				}
				if _, err := m.Marshal(); err == nil {
					t.Fatal("v1 was encoded")
				}
				return
			}
			got, err := m.MarshalWith(f.opts())
			if !f.ok() {
				if err == nil {
					t.Fatalf("Marshal = %q, want an error", got)
				}
				if f.Error != "" && StatusOf(err) != f.Error {
					t.Fatalf("Marshal: %v, want %s", err, f.Error)
				}
				return
			}
			if err != nil || got != f.Wire {
				t.Fatalf("Marshal = %q, %v; want %q", got, err, f.Wire)
			}
		})
	}
	for _, f := range c.EncodeGen {
		t.Run(f.Name, func(t *testing.T) {
			m := f.message()
			for _, g := range f.ArgsGen {
				m.Args = append(m.Args, strings.Repeat(g.Fill, g.N))
			}
			got, err := m.MarshalWith(f.opts())
			if !f.ok() {
				if err == nil {
					t.Fatalf("encoded %d bytes, want an error", len(got))
				}
				if f.Error != "" && StatusOf(err) != f.Error {
					t.Fatalf("Marshal: %v, want %s", err, f.Error)
				}
				return
			}
			if err != nil || len(got) != f.WireLen {
				t.Fatalf("Marshal = %d bytes, %v; want %d", len(got), err, f.WireLen)
			}
			if back, err := ParseWith(got, f.opts()); err != nil || !sameArgs(back.Args, m.Args) {
				t.Fatalf("does not parse back: %v", err)
			}
		})
	}
}

func TestConformanceStream(t *testing.T) {
	c := loadConformance(t)
	if len(c.Stream) == 0 {
		t.Fatal("the table has no stream section")
	}
	for _, s := range c.Stream {
		t.Run(s.Name, func(t *testing.T) {
			if len(s.Frames) != len(s.Outcomes) {
				t.Fatal("frames and outcomes differ in number")
			}
			st := newStreamState()
			for i, f := range s.Frames {
				got, err := st.feed([]byte(f))
				if err != nil || got != s.Outcomes[i] {
					t.Fatalf("frame %d: %q, %v; want %q", i, got, err, s.Outcomes[i])
				}
			}
		})
	}
}

// The same frames, through the request table the client uses: each case must
// end the way the stream rules say, and what follows a finished or void
// reply must be swallowed.
func TestConformanceStreamThroughTheTable(t *testing.T) {
	c := loadConformance(t)
	for _, s := range c.Stream {
		t.Run(s.Name, func(t *testing.T) {
			tab, err := newReqTable("ME", 16)
			if err != nil {
				t.Fatal(err)
			}
			defer tab.close()
			if _, err := tab.openID("a1", "SRV", time.Minute, 0); err != nil {
				// the cases that open nothing for "a1" do not exist; a1 is always the id
				t.Fatal(err)
			}
			ended := false
			for i, f := range s.Frames {
				r := tab.feed([]byte(f))
				want := s.Outcomes[i]
				switch {
				case ended:
					if r.kind != matchSuppress {
						t.Fatalf("frame %d after the end reached the table as %d, want suppressed", i, r.kind)
					}
				case strings.HasPrefix(want, "VIOLATION"):
					if r.kind != matchVoid {
						t.Fatalf("frame %d: %d, want void", i, r.kind)
					}
					if got := "VIOLATION:" + r.vio; got != want {
						t.Fatalf("frame %d: %s, want %s", i, got, want)
					}
					ended = true
				case strings.HasPrefix(want, "PART"):
					if r.kind != matchProgress || fmt.Sprintf("PART:%d", r.seq) != want {
						t.Fatalf("frame %d: %+v, want %s", i, r, want)
					}
				default:
					if r.kind != matchDone {
						t.Fatalf("frame %d: %d, want done", i, r.kind)
					}
					ended = true
				}
			}
		})
	}
}

func TestConformanceValues(t *testing.T) {
	c := loadConformance(t)
	if len(c.Values) == 0 {
		t.Fatal("the table has no values section")
	}
	for i, v := range c.Values {
		name := fmt.Sprintf("%d %s %q %q", i, v.Kind, v.Params, v.Value)
		t.Run(name, func(t *testing.T) {
			ty, err := ParseType(v.Kind, v.Params)
			if v.ParamsOK != nil && !*v.ParamsOK {
				if err == nil {
					t.Fatalf("ParseType accepted %+v", ty)
				}
				return
			}
			if err != nil {
				t.Fatalf("ParseType: %v", err)
			}
			got, err := ty.Check(v.Value)
			if v.OK != nil && !*v.OK {
				if err == nil {
					t.Fatalf("Check(%q) = %q, want an error", v.Value, got)
				}
				if StatusOf(err) != "E_TYPE" {
					t.Fatalf("Check: %v, want E_TYPE", err)
				}
				if v.Kind != "int" && len(v.Value) > 8 && strings.Contains(err.Error(), v.Value) {
					t.Errorf("the error quotes the value: %v", err)
				}
				return
			}
			if err != nil || got != v.Canon {
				t.Fatalf("Check(%q) = %q, %v; want %q", v.Value, got, err, v.Canon)
			}
			if again, err := ty.Check(got); err != nil || again != got {
				t.Fatalf("the canonical form %q is not a fixed point: %q, %v", got, again, err)
			}
		})
	}
}

func TestConformanceReg(t *testing.T) {
	c := loadConformance(t)
	if len(c.Reg) == 0 {
		t.Fatal("the table has no reg section")
	}
	for _, r := range c.Reg {
		t.Run(r.Name, func(t *testing.T) {
			got, err := ParseReg(r.Wire)
			if r.OK != nil && !*r.OK {
				if err == nil {
					t.Fatalf("ParseReg accepted %+v", got)
				}
				if r.Error != "" && StatusOf(err) != r.Error {
					t.Fatalf("ParseReg: %v, want %s", err, r.Error)
				}
				return
			}
			if err != nil {
				t.Fatalf("ParseReg: %v", err)
			}
			eq := func(what string, ok bool) {
				if !ok {
					t.Errorf("%s differs: %+v", what, got)
				}
			}
			if r.Class != nil {
				eq("class", int(got.Class) == *r.Class)
			}
			if r.MaxFrame != nil {
				eq("max_frame", got.MaxFrame == *r.MaxFrame)
			}
			if r.Product != nil {
				eq("product", got.Product == *r.Product)
			}
			if r.Version != nil {
				eq("version", got.Version == *r.Version)
			}
			if r.RegName != nil {
				eq("name", got.Name == *r.RegName)
			}
			if r.Desc != nil {
				eq("desc", got.Desc == *r.Desc)
			}
			if r.Type != nil {
				eq("type", got.Type.Kind == *r.Type)
			}
			if r.Writable != nil {
				eq("writable", got.Writable == *r.Writable)
			}
			if r.Confirm != nil {
				eq("confirm", got.Confirm == *r.Confirm)
			}
			if r.IntMin != nil {
				eq("int_min", got.Type.Min == *r.IntMin)
			}
			if r.IntMax != nil {
				eq("int_max", got.Type.Max == *r.IntMax)
			}
		})
	}
}
