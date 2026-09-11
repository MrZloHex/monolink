package monolink

import (
	"regexp"
	"runtime/debug"
)

// pseudoVersion matches the version Go stamps on a build from an untagged
// commit: v0.0.0-20260910230053-59df2f9b670d+dirty. Long, and it says no
// more than the commit does.
var pseudoVersion = regexp.MustCompile(`[0-9]{14}-[0-9a-f]{12}`)

// BuildVersion is the version a node reports in REG:NODE and VERSION
// (SPEC §37), read from the binary itself: the tag when built exactly at
// one, otherwise the commit it was built from — with "-dirty" when the
// tree had uncommitted changes — or "devel" when there is neither. Nothing
// to keep up to date by hand, and never wrong about what is running.
func BuildVersion() string {
	info, ok := debug.ReadBuildInfo()
	if !ok {
		return "devel"
	}
	if v := info.Main.Version; v != "" && v != "(devel)" && !pseudoVersion.MatchString(v) {
		return v
	}
	var rev string
	var dirty bool
	for _, s := range info.Settings {
		switch s.Key {
		case "vcs.revision":
			rev = s.Value
		case "vcs.modified":
			dirty = s.Value == "true"
		}
	}
	if rev == "" {
		return "devel"
	}
	if len(rev) > 7 {
		rev = rev[:7]
	}
	if dirty {
		rev += "-dirty"
	}
	return rev
}
