package iapsrv

import (
	"log"
	"time"

	dispremote "ipodbt/iap/lingo-dispremote"
	"ipodbt/player"
)

// What a car sets this soon after it took over was not a button.
const setupTime = 2 * time.Second

// repeatMapper makes the three repeat modes of the phone available to cars that
// know only two.
//
// Some know "repeat" only as on or off, and set theirs without being asked when
// they connect: a 2012 Chevrolet Cruze says "all" and means "not this song".
// That would change the phone every time. So the phone is left alone then, and
// afterwards "on" repeats the song, while "off" goes back and forth between off
// and all. A 2020 Bolt has three modes and sets none by itself.
type repeatMapper struct {
	setupAt  time.Time
	twoModes bool
	seen     uint8         // modes the car has set, one bit each
	far      player.Repeat // last one of off and all
	on       player.Repeat // last one of all and one, for cars without "one"
}

func (r *repeatMapper) reset(phone player.Repeat) {
	*r = repeatMapper{}
	r.phoneChanged(phone)
}

func (r *repeatMapper) phoneChanged(phone player.Repeat) {
	if phone != player.RepeatOne {
		r.far = phone
	}
}

func (r *repeatMapper) knowsOne() bool {
	return r.seen&(1<<player.RepeatOne) != 0 || r.seen&(1<<player.RepeatOff) == 0
}

// set returns what the phone should do when the car sets a mode, if anything.
func (r *repeatMapper) set(mode player.Repeat, now time.Time) (phone player.Repeat, ok bool) {
	if !r.setupAt.IsZero() && now.Sub(r.setupAt) < setupTime {
		r.twoModes = true
		r.seen = 1 << mode
		if mode != player.RepeatOne {
			return mode, false
		}
	}
	r.seen |= 1 << mode
	if r.seen == 7 {
		r.twoModes = false
	}
	if r.twoModes {
		switch {
		case r.knowsOne():
			if mode != player.RepeatOne {
				mode = other(r.far, player.RepeatAll, player.RepeatOff)
			}
		case mode == player.RepeatAll:
			mode = other(r.on, player.RepeatAll, player.RepeatOne)
			r.on = mode
		}
	}
	r.phoneChanged(mode)
	return mode, true
}

func other(last, a, b player.Repeat) player.Repeat {
	if last == a {
		return b
	}
	return a
}

// told is the mode of the phone in terms of the car.
func (r *repeatMapper) told(phone player.Repeat) player.Repeat {
	switch {
	case !r.twoModes:
		return phone
	case r.knowsOne():
		if phone == player.RepeatOne {
			return player.RepeatOne
		}
		if r.seen&(1<<player.RepeatAll) != 0 {
			return player.RepeatAll
		}
		return player.RepeatOff
	case phone != player.RepeatOff:
		return player.RepeatAll
	}
	return player.RepeatOff
}

func (s *Server) setRepeat(mode byte) byte {
	if mode > 2 {
		return byte(dispremote.ACKStatusBadParam)
	}
	actions := [...]player.Action{player.SetRepeatOff, player.SetRepeatOne, player.SetRepeatAll}
	phone, ok := s.repeat.set(player.Repeat(mode), s.now())
	if ok {
		s.do(actions[phone])
	} else {
		log.Printf("car: %v by itself, ignored", actions[mode])
	}
	return 0
}
