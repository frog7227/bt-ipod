// Command ipod-bt is an iPod for the car's USB port and a Bluetooth speaker
// for the phone.
package main

import (
	"errors"
	"flag"
	"io"
	"log"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"ipodbt/bt"
	"ipodbt/config"
	"ipodbt/iap/hid"
	"ipodbt/iap/trace"
	"ipodbt/iapsrv"
	"ipodbt/player"
)

var version = "dev"

func main() {
	var (
		configPath = flag.String("c", "/etc/ipod-bt.conf", "configuration `file`")
		device     = flag.String("d", "/dev/iap0", "iAP character `device`")
		stateDir   = flag.String("state", "/var/lib/ipod-bt", "`directory` for persistent state")
		tracePath  = flag.String("trace", "", "record the iAP traffic to a `file`")
		logPath    = flag.String("log", "", "log to a `file` instead of stderr")
		logDir     = flag.String("logdir", "", "also log to a new file in `directory`, if DEBUG=1")
		noGadget   = flag.Bool("no-gadget", false, "leave the USB gadget module alone")
		noAudio    = flag.Bool("no-audio", false, "do not run bluealsad and bluealsa-aplay")
	)
	flag.Parse()
	log.SetFlags(log.Lmicroseconds)
	if *logPath != "" {
		if f, err := openLog(*logPath); err != nil {
			log.Print(err)
		} else {
			log.SetOutput(f)
		}
	}
	cfg, errs := config.Load(*configPath)
	if cfg.Debug && *logDir != "" {
		if f, err := openLogDir(*logDir); err != nil {
			log.Print(err)
		} else {
			log.SetOutput(io.MultiWriter(os.Stderr, f))
		}
	}
	log.Printf("ipod-bt %s", version)
	for _, err := range errs {
		log.Printf("config: %v", err)
	}

	if cfg.Debug {
		go logKernel(*logDir != "" || *logPath != "")
	}

	pin := cfg.Pin
	if cfg.PairingMode != "pin" {
		pin = ""
	}
	phone := bt.New(bt.Options{
		Name:         cfg.Name,
		Pin:          pin,
		Discoverable: cfg.Discoverable,
		AutoConnect:  cfg.AutoConnect,
		LastFile:     filepath.Join(*stateDir, "last-device"),
		Debug:        cfg.Debug,
	})
	go phone.Run()

	if !*noAudio {
		// The player comes first: what the decoder produces in a rush after a
		// gap has to be taken away before the pipe between them is full.
		go supervise(bluealsad(cfg), 10)
		go supervise(aplay(cfg), 12)
	}

	go car(cfg, *device, *stateDir, *tracePath, !*noGadget, phone)

	stop := make(chan os.Signal, 1)
	signal.Notify(stop, syscall.SIGTERM, syscall.SIGINT)
	<-stop
}

func bluealsad(cfg config.Config) []string {
	args := []string{"bluealsad", "--profile=a2dp-sink", "--loglevel=warning"}
	enabled := map[string]bool{}
	for _, codec := range cfg.Codecs {
		enabled[codec] = true
	}
	for _, codec := range []string{"AAC", "aptX", "aptX-HD"} {
		if enabled[codec] {
			args = append(args, "--codec="+codec)
		} else {
			args = append(args, "--codec=-"+codec)
		}
	}
	if cfg.Force44k1 {
		args = append(args, "--a2dp-force-audio-cd")
	}
	return args
}

func aplay(cfg config.Config) []string {
	resampler := cfg.Resampler
	if resampler == "auto" {
		resampler = "sinc-fastest"
	}
	volume := "none"
	if cfg.PhoneVolume {
		volume = "software"
	}
	return []string{"bluealsa-aplay", "--loglevel=warning", "--single-audio",
		"--pcm=plughw:CARD=iPodUSB", "--volume=" + volume, "--resampler=" + resampler,
		// aplay keeps 3 to 4 periods in reserve. The buffer is larger, for what
		// arrives in a rush after a gap.
		"--pcm-period-time=" + strconv.Itoa(cfg.Buffer*1000/3),
		"--pcm-buffer-time=" + strconv.Itoa(min(cfg.Buffer*2+200, 1450)*1000)}
}

// startRealtime starts a program that is always served before everything
// ordinary, so that nothing on the Pi can interrupt the sound. Children get the
// priority of the thread that starts them.
func startRealtime(cmd *exec.Cmd, priority int32) error {
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	const schedOther, schedRR = 0, 2
	if err := setScheduler(schedRR, priority); err != nil {
		log.Printf("no real time priority: %v", err)
	} else {
		defer setScheduler(schedOther, 0)
	}
	return cmd.Start()
}

func setScheduler(policy uintptr, priority int32) error {
	_, _, errno := syscall.Syscall(syscall.SYS_SCHED_SETSCHEDULER, 0, policy, uintptr(unsafe.Pointer(&priority)))
	if errno != 0 {
		return errno
	}
	return nil
}

// supervise keeps a helper process running.
func supervise(args []string, priority int32) {
	for {
		cmd := exec.Command(args[0], args[1:]...)
		cmd.Stdout, cmd.Stderr = log.Writer(), log.Writer()
		// must not survive us, a second instance could not start
		cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGTERM}
		start := time.Now()
		log.Printf("starting %s", strings.Join(args, " "))
		err := startRealtime(cmd, priority)
		if err == nil {
			err = cmd.Wait()
		}
		log.Printf("%s exited after %v: %v", args[0], time.Since(start).Round(time.Millisecond), err)
		time.Sleep(time.Second)
	}
}

// car runs the iAP side.
func car(cfg config.Config, path, stateDir, tracePath string, manage bool, phone *bt.Manager) {
	var link *hid.Transport
	var dev *os.File
	srv := iapsrv.New(iapsrv.Options{
		Name:     cfg.Name,
		Serial:   serial(),
		Autoplay: cfg.Autoplay,
		Debug:    cfg.Debug,
	}, phone, func(frame []byte) error {
		// a car that does not listen must not keep us from anything else
		dev.SetWriteDeadline(time.Now().Add(250 * time.Millisecond))
		err := link.WriteFrame(frame)
		if err != nil {
			log.Printf("iap: write: %v", err)
		}
		return err
	})

	saved := filepath.Join(stateDir, "usb-identity")
	ids := []identity{{name: "loaded by somebody else", model: iapsrv.IPhone4}}
	if manage {
		last, _ := os.ReadFile(saved)
		ids = preferred(identities(cfg), strings.TrimSpace(string(last)))
	}
	ticker := time.NewTicker(100 * time.Millisecond)
	state := ""
	for try := 0; ; try++ {
		id := ids[try%len(ids)]
		if manage {
			loadGadget(id)
		}
		srv.SetModel(id.model)
		dev = openDevice(path)
		log.Printf("%s opened, visible to the car", path)

		var rw io.ReadWriter = dev
		if tracePath != "" {
			if f, err := os.Create(tracePath); err != nil {
				log.Print(err)
			} else {
				rw = trace.NewTracer(f, dev)
			}
		}
		link = hid.NewTransport(hid.NewReportReader(rw), hid.NewReportWriter(rw), hid.OutDefs)
		link.SetHighSpeed(false)
		frames := make(chan []byte, 32)
		go readFrames(link, frames)

		wait := patience{limit: patienceFor(try, len(ids))}
		for silent := false; !silent; {
			select {
			case frame, ok := <-frames:
				if !ok {
					silent, try = true, try-1 // the device is gone, same again
					break
				}
				if !wait.greeted {
					log.Printf("car: greets the %q", id.name)
				}
				wait.heard(time.Now())
				srv.HandleFrame(frame)
				if !wait.spoke && srv.Engaged() {
					wait.spoke = true
					log.Printf("car: accepts the %q", id.name)
					if manage && len(ids) > 1 {
						ids, try = preferred(ids, id.name), 0
						remember(saved, id.name)
					}
				}
			case st := <-phone.States():
				srv.SetState(st)
			case <-ticker.C:
				if now := udcAttr("state"); now != state {
					log.Printf("car: port is %q", now)
					if state == "configured" && now != "suspended" || now == "not attached" {
						srv.Reset()
					}
					state = now
					if now == "configured" {
						speed := udcAttr("current_speed")
						log.Printf("car: connected at %s", speed)
						link.SetHighSpeed(speed == "high-speed")
					}
				}
				srv.Tick()
				if wait.expired(state, time.Now()) {
					log.Printf("car: not interested in the %q", id.name)
					silent = true
				}
			}
		}
		dev.Close()
		for range frames { // until the reader has let go of the device
		}
		srv.Reset()
	}
}

func openDevice(path string) *os.File {
	for waiting := false; ; {
		dev, err := os.OpenFile(path, os.O_RDWR, 0)
		if err == nil {
			return dev
		}
		if !waiting {
			log.Printf("waiting: %v", err)
			waiting = true
		}
		time.Sleep(50 * time.Millisecond)
	}
}

func readFrames(link *hid.Transport, frames chan<- []byte) {
	defer close(frames)
	for {
		frame, err := link.ReadFrame()
		if errors.Is(err, os.ErrClosed) || errors.Is(err, io.EOF) {
			return
		}
		if err != nil {
			log.Printf("iap: %v", err)
			time.Sleep(10 * time.Millisecond)
			continue
		}
		frames <- frame
	}
}

// remember what worked, for a quick start the next time
func remember(file, name string) {
	if old, _ := os.ReadFile(file); string(old) == name {
		return
	}
	if err := os.WriteFile(file+".new", []byte(name), 0o644); err != nil {
		log.Print(err)
		return
	}
	os.Rename(file+".new", file)
	go syscall.Sync()
}

var _ player.Controls = (*bt.Manager)(nil)

func serial() string {
	b, _ := os.ReadFile("/proc/device-tree/serial-number")
	if s := strings.Trim(string(b), "\x00\n"); s != "" {
		return strings.ToUpper(s)
	}
	return "000000000000"
}
