package marshal

import "testing"

func TestAStarCoversWholePartsOfAName(t *testing.T) {
	for p, want := range map[string]bool{
		"*":                     true,
		"VERTEX.*":              true,
		"VERTEX.SET.*":          true,
		"VERTEX.SET.LED.BRIGHT": true,
		"VERTEX*":               false,
		"VERTEX.GET.LED*":       false,
		"UKAZ*":                 false,
		"*.GET":                 false,
		"VERTEX.**":             false,
		"":                      false,
	} {
		if got := ValidPattern(p); got != want {
			t.Errorf("ValidPattern(%q) = %v, want %v", p, got, want)
		}
	}
}
