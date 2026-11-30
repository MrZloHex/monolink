package monolink

/*
#include "bridge.h"
*/
import "C"

// RegKind is what a REG frame registers.
type RegKind int

const (
	RegNode RegKind = C.ML_REG_NODE
	RegProp RegKind = C.ML_REG_PROP
	RegAct  RegKind = C.ML_REG_ACT
)

// Reg is a parsed REG frame (SPEC section 20), validated by the core.
type Reg struct {
	Kind RegKind

	// NODE
	Class    Class
	Product  string
	Version  string
	MaxFrame int

	// PROP and ACT
	Name     string
	Desc     string
	Type     Type
	Writable bool // PROP: access has w
	Confirm  bool // PROP: access has c
}

// ParseReg validates a REG frame (as received on the wire) and decodes it.
func ParseReg(raw string) (Reg, error) { return parseRegBytes([]byte(raw)) }

func parseRegBytes(raw []byte) (Reg, error) {
	scratch := make([]byte, len(raw)+16)
	var r C.mlgo_reg
	if st := C.mlgo_reg_parse(bptr(raw), C.size_t(len(raw)), bptr(scratch), C.size_t(len(scratch)), &r); st != C.ML_OK {
		return Reg{}, coreErr(ErrFrame, st, "REG")
	}
	text := string(scratch)
	span := func(s C.ml_span) string { return text[s.off : s.off+s.len] }
	out := Reg{Kind: RegKind(r.reg)}
	switch out.Kind {
	case RegNode:
		out.Class = Class(r.class_id)
		out.Product, out.Version = span(r.product), span(r.version)
		out.MaxFrame = int(r.max_frame)
	default:
		out.Name, out.Desc = span(r.name), span(r.desc)
		out.Writable, out.Confirm = r.writable != 0, r.confirm != 0
		out.Type = Type{Kind: kindName[r.kind], Min: int64(r.min), Max: int64(r.max), MaxLen: int(r.max_len)}
		if r.kind == C.ML_K_ENUM {
			vals, err := SplitRecord(span(r.values))
			if err != nil {
				return Reg{}, err
			}
			out.Type.Values = vals
		}
	}
	return out, nil
}
