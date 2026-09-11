package marshal

import "testing"

func TestKDFRecordRoundTrip(t *testing.T) {
	k, err := NewKDF()
	if err != nil {
		t.Fatal(err)
	}
	back, err := ParseKDF(k.String())
	if err != nil {
		t.Fatalf("ParseKDF(%q): %v", k.String(), err)
	}
	if back.Verifier("hunter2") != k.Verifier("hunter2") {
		t.Fatal("verifier changed across the record")
	}
	if !ValidVerifier(k.Verifier("hunter2")) {
		t.Fatal("verifier has the wrong shape")
	}
}

// A record from the wire must not make a panel spend a gigabyte or skip
// the work altogether.
func TestParseKDFRefusesOutOfBounds(t *testing.T) {
	for _, s := range []string{
		"",
		"scrypt|19456|2|1|AAAAAAAAAAAAAAAAAAAAAA",
		"argon2id|19456|2|1",
		"argon2id|1024|2|1|AAAAAAAAAAAAAAAAAAAAAA",    // too cheap
		"argon2id|4194304|2|1|AAAAAAAAAAAAAAAAAAAAAA", // 4 GiB
		"argon2id|19456|0|1|AAAAAAAAAAAAAAAAAAAAAA",
		"argon2id|19456|2|0|AAAAAAAAAAAAAAAAAAAAAA",
		"argon2id|19456|2|1|AAAA",        // salt too short
		"argon2id|19456|2|1|not base64!", // salt unreadable
	} {
		if _, err := ParseKDF(s); err == nil {
			t.Errorf("ParseKDF(%q) accepted", s)
		}
	}
}

func TestProofIsBoundToEverything(t *testing.T) {
	v := "aa"
	p := Proof(v, "mzh", "MONOVIEW", "n1")
	if !CheckProof(v, "mzh", "MONOVIEW", "n1", p) {
		t.Fatal("proof does not check")
	}
	for _, tc := range []struct{ v, name, panel, nonce string }{
		{"ab", "mzh", "MONOVIEW", "n1"},
		{v, "dasha", "MONOVIEW", "n1"},
		{v, "mzh", "MONOWEB", "n1"},
		{v, "mzh", "MONOVIEW", "n2"},
	} {
		if CheckProof(tc.v, tc.name, tc.panel, tc.nonce, p) {
			t.Errorf("proof accepted for %+v", tc)
		}
	}
}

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
