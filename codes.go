//go:build cgo

package monolink

// Verbs. SPEC.txt Appendix A.
const (
	VerbPing = "PING"
	VerbPong = "PONG"
	VerbOK   = "OK"
	VerbErr  = "ERR"
	VerbGet  = "GET"
	VerbSet  = "SET"
	VerbDo   = "DO"
	VerbPub  = "PUB"
	VerbReg  = "REG"
	VerbFire = "FIRE"
	VerbAuth = "AUTH"
	VerbNew  = "NEW"
	VerbStop = "STOP"
	VerbMore = "MORE" // a part of a streamed reply (SPEC section 12)
	VerbEnd  = "END"  // the end of one
)

// Error codes used as ERR reply nouns (SPEC §13).
const (
	CodeVerb     = "VERB"     // no such verb here
	CodeNoun     = "NOUN"     // no such noun for that verb
	CodeArgc     = "ARGC"     // wrong number of arguments
	CodeArg      = "ARG"      // an argument would not parse
	CodeNAC      = "NAC"      // no such thing
	CodeState    = "STATE"    // not possible right now
	CodeBusy     = "BUSY"     // already doing that
	CodeTimeout  = "TIMEOUT"  // something this node depends on did not answer
	CodeDenied   = "DENIED"   // not permitted
	CodeMem      = "MEM"      // out of memory
	CodeInternal = "INTERNAL" // a fault here, not in the request
)

// All is the broadcast address.
const All = "ALL"
