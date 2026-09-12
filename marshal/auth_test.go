package marshal

import "testing"

func TestAllowed(t *testing.T) {
	cases := []struct {
		grants []string
		action string
		want   bool
	}{
		{[]string{"*"}, "VERTEX.SET.LED.BRIGHT", true},
		{[]string{"VERTEX.*"}, "VERTEX.SET.LED.BRIGHT", true},
		{[]string{"VERTEX.*"}, "UKAZ.DO.PRINT.TEXT", false},
		{[]string{"UKAZ.DO.PRINT.*"}, "UKAZ.DO.PRINT.AGENDA", true},
		{[]string{"UKAZ.DO.PRINT.*"}, "UKAZ.SET.STATION", false},
		{[]string{"GOVERNOR.GET.*"}, "GOVERNOR.NEW.EVENT", false},
		{[]string{"GOVERNOR.GET.EVENTS"}, "GOVERNOR.GET.EVENTS", true},
		{[]string{"GOVERNOR.GET.EVENTS"}, "GOVERNOR.GET.EVENTSX", false},
		{nil, "VERTEX.ON.LAMP", false}, // deny by absence
	}
	for _, c := range cases {
		if got := Allowed(c.grants, c.action); got != c.want {
			t.Errorf("Allowed(%q, %q) = %v, want %v", c.grants, c.action, got, c.want)
		}
	}
}

func TestActionDropsBubbleAndActor(t *testing.T) {
	if got := Action("home/VERTEX.mzh", "SET", "LED.BRIGHT"); got != "VERTEX.SET.LED.BRIGHT" {
		t.Fatalf("Action = %q", got)
	}
}

func TestNamesAndPatterns(t *testing.T) {
	for _, n := range []string{"mzh", "dasha", "a1", "x-y_z"} {
		if !ValidName(n) {
			t.Errorf("ValidName(%q) = false", n)
		}
	}
	for _, n := range []string{"", "MZH", "-a", "a.b", "a:b", "a/b", "abcdefghijklmnopqrstuvwxyz0123456"} {
		if ValidName(n) {
			t.Errorf("ValidName(%q) = true", n)
		}
	}
	for _, p := range []string{"*", "VERTEX.*", "UKAZ.DO.PRINT.AGENDA"} {
		if !ValidPattern(p) {
			t.Errorf("ValidPattern(%q) = false", p)
		}
	}
	for _, p := range []string{"", "VE*TEX", "A:B", "A|B", "**"} {
		if ValidPattern(p) {
			t.Errorf("ValidPattern(%q) = true", p)
		}
	}
}
