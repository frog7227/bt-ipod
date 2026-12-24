package iapsrv

import (
	"testing"
	"time"

	"ipodbt/player"
)

// phone obeys and reports the repeat mode.
func (c *car) obey() {
	st := c.srv.state
	for _, a := range c.actions {
		switch a {
		case player.SetRepeatOff:
			st.Repeat = player.RepeatOff
		case player.SetRepeatOne:
			st.Repeat = player.RepeatOne
		case player.SetRepeatAll:
			st.Repeat = player.RepeatAll
		}
	}
	c.srv.SetState(st)
}

// connect is what a car does first. It sets a repeat mode if there is one.
func (c *car) connect(phone player.Repeat, set string) {
	st := c.song("Song")
	st.Repeat = phone
	c.srv.SetState(st)
	c.send("00 05")
	c.send("04 002f")
	if set != "" {
		c.expect("ack", c.send("04 0031 "+set+" 01"), "04 0001 00 0031")
	}
	c.now = c.now.Add(3 * time.Second)
}

func (c *car) press(what, mode string, want player.Action, told string) {
	c.t.Helper()
	c.expect(what, c.send("04 0031 "+mode+" 01"), "04 0001 00 0031")
	got := append([]player.Action(nil), c.actions...)
	c.obey()
	c.actions = got
	c.expectActions(what, want)
	c.expect(what+", told", c.send("04 002f"), "04 0030 "+told)
	c.now = c.now.Add(time.Second)
}

func TestRepeatThreeModes(t *testing.T) { // 2020 Bolt
	c := newCar(t)
	c.connect(player.RepeatOff, "")
	for i := 0; i < 2; i++ {
		c.press("all", "02", player.SetRepeatAll, "02")
		c.press("one", "01", player.SetRepeatOne, "01")
		c.press("off", "00", player.SetRepeatOff, "00")
	}
}

func TestRepeatOnOff(t *testing.T) { // 2012 Cruze: "all" is off, "one" is on
	c := newCar(t)
	c.connect(player.RepeatOff, "02")
	c.expectActions("connecting leaves the phone alone")
	for i := 0; i < 2; i++ {
		c.press("on", "01", player.SetRepeatOne, "01")
		c.press("off, first time", "02", player.SetRepeatAll, "02")
		c.press("on again", "01", player.SetRepeatOne, "01")
		c.press("off, second time", "02", player.SetRepeatOff, "02")
	}

	// changed on the phone meanwhile
	st := c.srv.state
	st.Repeat = player.RepeatAll
	c.srv.SetState(st)
	c.press("on", "01", player.SetRepeatOne, "01")
	c.press("off", "02", player.SetRepeatOff, "02")

	// other source and back
	c.connect(player.RepeatAll, "02")
	c.expectActions("coming back leaves the phone alone")
	c.press("on", "01", player.SetRepeatOne, "01")
	c.press("off", "02", player.SetRepeatOff, "02")

	c.srv.Reset() // the next car is a Bolt
	c.connect(player.RepeatOff, "")
	c.press("all", "02", player.SetRepeatAll, "02")
	c.press("one", "01", player.SetRepeatOne, "01")
	c.press("off", "00", player.SetRepeatOff, "00")
}

func TestRepeatOnOffWithoutOne(t *testing.T) { // "all" is on, "off" is off
	c := newCar(t)
	c.connect(player.RepeatOff, "00")
	c.expectActions("connecting leaves the phone alone")
	for i := 0; i < 2; i++ {
		c.press("on", "02", player.SetRepeatAll, "02")
		c.press("off", "00", player.SetRepeatOff, "00")
		c.press("on, second time", "02", player.SetRepeatOne, "02")
		c.press("off", "00", player.SetRepeatOff, "00")
	}
}

// It asked for three after all.
func TestRepeatThreeModesAfterSetup(t *testing.T) {
	c := newCar(t)
	c.connect(player.RepeatOff, "00")
	c.press("all", "02", player.SetRepeatAll, "02")
	c.press("one", "01", player.SetRepeatOne, "01")
	c.press("off", "00", player.SetRepeatOff, "00")
	c.press("all", "02", player.SetRepeatAll, "02")
	c.press("one", "01", player.SetRepeatOne, "01")
}
