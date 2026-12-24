// Package player holds the state of the remote (Bluetooth) media player and
// the controls it accepts.
package player

import "time"

type Status int

const (
	Stopped Status = iota
	Playing
	Paused
)

func (s Status) String() string {
	return [...]string{"stopped", "playing", "paused"}[s]
}

type Repeat int

const (
	RepeatOff Repeat = iota
	RepeatOne
	RepeatAll
)

type Track struct {
	Title    string
	Artist   string
	Album    string
	Genre    string
	Duration time.Duration
}

// Same tells whether both describe the same song. The duration is left out,
// phones often deliver it later than the rest.
func (t Track) Same(o Track) bool {
	return t.Title == o.Title && t.Artist == o.Artist && t.Album == o.Album
}

// State is a snapshot, it is passed around by value.
type State struct {
	Connected bool
	Device    string // name of the phone
	Status    Status
	Track     Track
	Shuffle   bool
	Repeat    Repeat

	// playback position at the time PositionAt
	Position   time.Duration
	PositionAt time.Time
}

// PositionNow extrapolates the playback position.
func (s State) PositionNow(now time.Time) time.Duration {
	pos := s.Position
	if s.Status == Playing && !s.PositionAt.IsZero() {
		if d := now.Sub(s.PositionAt); d > 0 {
			pos += d
		}
	}
	if s.Track.Duration > 0 && pos > s.Track.Duration {
		pos = s.Track.Duration
	}
	if pos < 0 {
		pos = 0
	}
	return pos
}

type Action int

const (
	Play Action = iota
	Pause
	Stop
	Next
	Previous
	FastForward
	Rewind
	ShuffleOn
	ShuffleOff
	SetRepeatOff
	SetRepeatOne
	SetRepeatAll
)

func (a Action) String() string {
	return [...]string{"play", "pause", "stop", "next", "previous",
		"fast forward", "rewind", "shuffle on", "shuffle off",
		"repeat off", "repeat one", "repeat all"}[a]
}

// Controls performs actions on the phone. Do must not block.
type Controls interface {
	Do(Action)
}
