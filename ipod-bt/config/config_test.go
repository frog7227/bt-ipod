package config

import (
	"os"
	"reflect"
	"strings"
	"testing"
)

func TestShippedFileIsTheDefault(t *testing.T) {
	f, err := os.ReadFile("../../ipod-bt.conf")
	if err != nil {
		t.Skip(err)
	}
	for _, text := range []string{string(f), strings.ReplaceAll(string(f), "\n", "\r\n")} {
		c, errs := Parse(strings.NewReader(text))
		if errs != nil {
			t.Error(errs)
		}
		if !reflect.DeepEqual(c, Default()) {
			t.Errorf("got %+v, want %+v", c, Default())
		}
	}
}

func TestParse(t *testing.T) {
	c, errs := Parse(strings.NewReader("\ufeffNAME=\"My Car\"\r\nPIN=12ab\nPIN = 123456\nCODECS=sbc\nAUTOPLAY=yes\nFOO=1\njunk\n"))
	if len(errs) != 3 {
		t.Errorf("errors: %v", errs)
	}
	if c.Name != "My Car" || c.Pin != "123456" || len(c.Codecs) != 0 || !c.Autoplay {
		t.Errorf("%+v", c)
	}
}
