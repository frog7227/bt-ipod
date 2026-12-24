// Package iapsrv makes the car believe it is talking to an iPod whose player
// is the one of the connected phone.
package iapsrv

import (
	"encoding/binary"
	"log"
	"time"

	ipod "ipodbt/iap"
	audio "ipodbt/iap/lingo-audio"
	dispremote "ipodbt/iap/lingo-dispremote"
	extremote "ipodbt/iap/lingo-extremote"
	general "ipodbt/iap/lingo-general"
	simpleremote "ipodbt/iap/lingo-simpleremote"
	"ipodbt/player"
)

const sampleRate = 44100

// The phone does not tell what is before and after the current song, so the
// car sees a playlist of three with the current song in the middle: neither
// "next" nor "previous" is ever greyed out, and selecting the one after
// (before) means "next" ("previous"). It must be short: cars read all of it
// when it is opened, and take no other command until they are done.
// The index never changes. Cars fetch the details again whenever they are told
// the index, a 2020 Bolt at least does so for an unchanged one.
const (
	playlistLen  = 3
	currentTrack = 1
)

// How long the phone may take to report that it plays or pauses. Until then
// what it was told counts.
const obeyTime = 1500 * time.Millisecond

// A held button repeats its status every 30-100 ms.
const buttonTimeout = time.Second

// How often a changed position is reported while playing.
const positionInterval = 500 * time.Millisecond

type Options struct {
	Name     string // name of the "iPod"
	Serial   string
	Autoplay bool // start playback once the car starts to stream
	Debug    bool
}

// Server handles one car connection at a time. It is not safe for concurrent
// use, everything has to be called from the same goroutine.
type Server struct {
	opts  Options
	ctl   player.Controls
	out   func(packet []byte) error
	now   func() time.Time
	serde ipod.CommandSerde

	model Model
	dev   *device
	state player.State

	told   player.Action // the last Play or Pause
	toldAt time.Time

	buttons   uint32
	buttonsAt time.Time
	seeking   player.Action // FastForward, Rewind or Play for none

	dbTracks bool // the car browses or selected from the database
	engaged  bool // the car went all the way through the introduction

	repeat repeatMapper

	extEvents  uint32
	dispEvents uint32
	changed    uint32 // display remote events since the last status request
	lastPosAt  time.Time
	lastPos    time.Duration
}

func New(opts Options, ctl player.Controls, out func([]byte) error) *Server {
	s := &Server{opts: opts, ctl: ctl, out: out, now: time.Now, model: IPhone4}
	s.Reset()
	return s
}

// Reset forgets everything about the car. To be called when it disconnects.
func (s *Server) Reset() {
	s.serde = ipod.CommandSerde{}
	s.dev = &device{opts: s.opts, model: s.model}
	s.buttons = 0
	s.seeking = player.Play
	s.toldAt = time.Time{}
	s.engaged = false
	s.dbTracks = false
	s.extEvents = 0
	s.dispEvents = 0
	s.changed = 0
	s.repeat.reset(s.state.Repeat)
	ipod.TrxReset()
}

// WriteCommand implements ipod.CommandWriter
func (s *Server) WriteCommand(cmd *ipod.Command) error {
	pkt, err := s.serde.MarshalCmd(cmd)
	if err != nil {
		log.Printf("iap: %v: %v", cmd.ID, err)
		return err
	}
	if s.opts.Debug {
		log.Printf("iap >> %T %+v", cmd.Payload, cmd.Payload)
	}
	w := ipod.NewPacketWriter()
	w.WritePacket(pkt)
	return s.out(w.Bytes())
}

// HandleFrame processes everything the car sent in one HID frame.
func (s *Server) HandleFrame(frame []byte) {
	r := ipod.NewPacketReader(frame)
	for {
		pkt, err := r.ReadPacket()
		if err != nil {
			// io.EOF, or garbage which leaves nothing to resync to
			break
		}
		if s.model.rejects(pkt) {
			if s.opts.Debug {
				log.Printf("iap << unknown to this model [% x]", pkt)
			}
			w := ipod.NewPacketWriter()
			w.WritePacket([]byte{0, 2, 4, pkt[1]})
			s.out(w.Bytes())
			continue
		}
		cmd, err := s.serde.UnmarshalCmd(pkt)
		if s.opts.Debug {
			log.Printf("iap << %T %+v [% x]", cmd.Payload, cmd.Payload, pkt)
		}
		if err != nil {
			log.Printf("iap: %v [% x]", err, pkt)
		}
		s.handle(cmd)
	}
}

// Engaged tells whether the car really uses us. Many greet everything that
// looks like an Apple device and lose interest after the first answers.
func (s *Server) Engaged() bool { return s.engaged }

func (s *Server) handle(cmd *ipod.Command) {
	if cmd.ID.LingoID() != ipod.LingoGeneralID {
		s.engaged = true
	} else if _, ok := cmd.Payload.(*general.RetDevAuthenticationSignature); ok {
		s.engaged = true
	}
	switch cmd.ID.LingoID() {
	case ipod.LingoGeneralID:
		s.handleGeneral(cmd)
	case ipod.LingoSimpleRemoteID:
		s.handleSimpleRemote(cmd)
	case ipod.LingoDisplayRemoteID:
		s.handleDispRemote(cmd)
	case ipod.LingoExtRemoteID:
		s.handleExtRemote(cmd)
	case ipod.LingoDigitalAudioID:
		s.handleAudio(cmd)
	}
}

func (s *Server) handleGeneral(cmd *ipod.Command) {
	if auth, ok := cmd.Payload.(*general.RetDevAuthenticationInfo); ok {
		if auth.Major < 2 || auth.CertCurrentSection >= auth.CertMaxSection {
			audio.Start(s)
		}
	}
	if _, ok := cmd.Payload.(*general.EnterRemoteUIMode); ok {
		s.repeat.setupAt = s.now()
	}
	wasExtended := s.dev.uimode == general.UIModeExtended
	general.HandleGeneral(cmd, s, s.dev)
	if wasExtended && s.dev.uimode != general.UIModeExtended {
		s.extEvents = 0
		s.dbTracks = false
	}
}

func (s *Server) handleAudio(cmd *ipod.Command) {
	switch cmd.Payload.(type) {
	case *audio.RetAccSampleRateCaps:
		ipod.Respond(cmd, s, &audio.TrackNewAudioAttributes{SampleRate: sampleRate})
		if s.opts.Autoplay && s.state.Connected && s.state.Status != player.Playing {
			s.do(player.Play)
		}
	}
}

func (s *Server) do(a player.Action) {
	log.Printf("car: %v", a)
	switch a {
	case player.Play, player.Pause:
		s.told, s.toldAt = a, s.now()
	}
	s.ctl.Do(a)
}

// playing is what the phone does, or is about to do.
func (s *Server) playing() bool {
	if s.now().Sub(s.toldAt) < obeyTime {
		return s.told == player.Play
	}
	return s.state.Status == player.Playing
}

func (s *Server) playPause() {
	if s.playing() {
		s.do(player.Pause)
	} else {
		s.do(player.Play)
	}
}

func (s *Server) seek(a player.Action) {
	s.seeking = a
	s.do(a)
}

func (s *Server) endSeek() {
	if s.seeking != player.Play {
		s.seeking = player.Play
		s.do(player.Play) // AVRCP ends a seek this way
	}
}

// selectTrack makes the best out of an index into the made up playlist.
func (s *Server) selectTrack(index uint32) {
	playing := s.playing()
	switch {
	case index > currentTrack:
		s.do(player.Next)
	case index < currentTrack:
		s.do(player.Previous)
	}
	// Some head units pause before they select and expect it to play
	if index == currentTrack || !playing {
		s.do(player.Play)
	}
}

func (s *Server) cycleRepeat() {
	switch s.state.Repeat {
	case player.RepeatOff:
		s.do(player.SetRepeatAll)
	case player.RepeatAll:
		s.do(player.SetRepeatOne)
	default:
		s.do(player.SetRepeatOff)
	}
}

func (s *Server) toggleShuffle() {
	if s.state.Shuffle {
		s.do(player.ShuffleOff)
	} else {
		s.do(player.ShuffleOn)
	}
}

func (s *Server) handleSimpleRemote(cmd *ipod.Command) {
	var buttons uint32
	switch msg := cmd.Payload.(type) {
	case *simpleremote.ContextButtonStatus:
		buttons = uint32(msg.State)
	case *simpleremote.AudioButtonStatus:
		// the first 13 bits are the same as those of the context buttons
		buttons = msg.ButtonStates.ButtonStates & 0x1fff
		ipod.Respond(cmd, s, &simpleremote.ACK{CmdID: uint8(cmd.ID.CmdID())})
	default:
		ipod.Respond(cmd, s, &simpleremote.ACK{Status: 0x04, CmdID: uint8(cmd.ID.CmdID())})
		return
	}

	pressed := buttons &^ s.buttons
	released := s.buttons &^ buttons
	s.buttons, s.buttonsAt = buttons, s.now()
	s.pressed(pressed)
	s.released(released)
}

func (s *Server) pressed(bits uint32) {
	for bit, action := range map[simpleremote.ContextButtonBit]func(){
		simpleremote.ContextButtonPlayPause:             s.playPause,
		simpleremote.ContextButtonPlayResume:            func() { s.do(player.Play) },
		simpleremote.ContextButtonPause:                 func() { s.do(player.Pause) },
		simpleremote.ContextButtonStop:                  func() { s.do(player.Pause) },
		simpleremote.ContextButtonPowerOff:              func() { s.do(player.Pause) },
		simpleremote.ContextButtonNextTrack:             func() { s.do(player.Next) },
		simpleremote.ContextButtonPreviousTrack:         func() { s.do(player.Previous) },
		simpleremote.ContextButtonNextAlbum:             func() { s.do(player.Next) },
		simpleremote.ContextButtonPreviousAlbum:         func() { s.do(player.Previous) },
		simpleremote.ContextButtonNextChapter:           func() { s.do(player.Next) },
		simpleremote.ContextButtonPreviousChapter:       func() { s.do(player.Previous) },
		simpleremote.ContextButtonShuffleSettingAdvance: s.toggleShuffle,
		simpleremote.ContextButtonRepeatSettingAdvance:  s.cycleRepeat,
		simpleremote.ContextButtonBeginFastForward:      func() { s.seek(player.FastForward) },
		simpleremote.ContextButtonBeginRewind:           func() { s.seek(player.Rewind) },
	} {
		if bits&uint32(bit) != 0 {
			action()
		}
	}
}

func (s *Server) released(bits uint32) {
	const seek = uint32(simpleremote.ContextButtonBeginFastForward | simpleremote.ContextButtonBeginRewind)
	if bits&seek != 0 {
		s.endSeek()
	}
}

// Tick must be called several times per second.
func (s *Server) Tick() {
	now := s.now()
	if s.buttons != 0 && now.Sub(s.buttonsAt) > buttonTimeout {
		s.released(s.buttons)
		s.buttons = 0
	}
	if now.Sub(s.lastPosAt) < positionInterval {
		return
	}
	pos := s.state.PositionNow(now)
	if pos == s.lastPos {
		return
	}
	s.notifyPosition(pos)
}

func (s *Server) notifyPosition(pos time.Duration) {
	seconds := pos/time.Second != s.lastPos/time.Second
	s.lastPosAt, s.lastPos = s.now(), pos

	s.notifyExt(extremote.EventPositionMs, extremote.PlayStatusChangePositionMs, be32(ms(pos)))
	s.notifyDisp(dispremote.InfoTypeTrackPositionMs)
	if seconds {
		s.notifyExt(extremote.EventPositionSec, extremote.PlayStatusChangePositionSec, be32(uint32(pos/time.Second)))
		s.notifyDisp(dispremote.InfoTypeTrackPositionSec)
	}
}

// SetState reports a changed player state to the car.
func (s *Server) SetState(st player.State) {
	old := s.state
	s.state = st

	if !s.track(old).Same(s.track(st)) {
		s.notifyTrack()
	} else if d := old.Track.Duration - st.Track.Duration; d >= time.Second || d <= -time.Second {
		// makes the car fetch the length again
		s.notifyTrack()
	}

	if s.playStatus(old) != s.playStatus(st) {
		ext := extremote.PlayStatusExtendedPaused
		if st.Status == player.Playing {
			ext = extremote.PlayStatusExtendedPlaying
		}
		s.notifyExt(extremote.EventExtended, extremote.PlayStatusChangeExtended, []byte{byte(ext)})
		s.notifyDisp(dispremote.InfoTypePlayStatus)
	}
	if old.Shuffle != st.Shuffle {
		s.notifyDisp(dispremote.InfoTypeShuffle)
	}
	if old.Repeat != st.Repeat {
		s.repeat.phoneChanged(st.Repeat)
		s.notifyDisp(dispremote.InfoTypeRepeat)
	}
	if old.Position != st.Position || old.Status != st.Status {
		s.notifyPosition(st.PositionNow(s.now()))
	}
}

func (s *Server) notifyTrack() {
	s.notifyExt(extremote.EventTrackIndex, extremote.PlayStatusChangeTrackIndex, be32(currentTrack))
	s.notifyExt(extremote.EventTrackUID, extremote.PlayStatusChangeTrackUID, trackUID(s.track(s.state)))
	s.notifyDisp(dispremote.InfoTypeTrackIndex)
}

func (s *Server) notifyExt(event uint32, change extremote.PlayStatusChange, data []byte) {
	if s.extEvents&event != 0 {
		ipod.Send(s, &extremote.PlayStatusChangeNotification{Status: change, Data: data})
	}
}

func (s *Server) notifyDisp(info dispremote.InfoType) {
	bit := uint32(1) << info
	s.changed |= bit
	if s.dispEvents&bit == 0 {
		return
	}
	data, err := (&dispremote.RetiPodStateInfo{InfoType: info, InfoData: s.stateInfo(info)}).MarshalBinary()
	if err != nil {
		log.Printf("iap: %v", err)
		return
	}
	ipod.Send(s, &dispremote.RemoteEventNotification{EventNum: data[0], EventData: data[1:]})
}

// track is what gets displayed, never empty.
func (s *Server) track(st player.State) player.Track {
	t := st.Track
	switch {
	case !st.Connected:
		return player.Track{Title: s.opts.Name, Artist: "Waiting for Bluetooth"}
	case t.Title == "" && t.Artist == "":
		t.Title = "Bluetooth Audio"
		t.Artist = st.Device
	case t.Title == "":
		t.Title = "Unknown"
	}
	return t
}

// playStatus never reports "stopped": head units take it as the end of the
// playlist and tend to switch to another source.
func (s *Server) playStatus(st player.State) dispremote.PlayStatusType {
	if st.Status == player.Playing {
		return dispremote.PlayStatusPlaying
	}
	return dispremote.PlayStatusPaused
}

func (s *Server) position() time.Duration {
	return s.state.PositionNow(s.now())
}

func ms(d time.Duration) uint32 { return uint32(d / time.Millisecond) }

func be32(v uint32) []byte { return binary.BigEndian.AppendUint32(nil, v) }
