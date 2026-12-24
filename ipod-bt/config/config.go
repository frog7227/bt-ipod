// Package config reads the KEY=VALUE configuration file.
package config

import (
	"bufio"
	"fmt"
	"io"
	"os"
	"strconv"
	"strings"
)

type Config struct {
	Name         string   // NAME
	Pin          string   // PIN
	PairingMode  string   // PAIRING_MODE: open or pin
	Discoverable string   // DISCOVERABLE: idle, always or never
	AutoConnect  bool     // AUTO_CONNECT
	Autoplay     bool     // AUTOPLAY
	Codecs       []string // CODECS
	Force44k1    bool     // FORCE_44K1
	Resampler    string   // RESAMPLER
	Buffer       int      // BUFFER_MS
	PhoneVolume  bool     // PHONE_VOLUME
	Debug        bool     // DEBUG
	ProductID    uint16   // PRODUCT_ID, 0: auto
	SwapConfigs  bool     // SWAP_CONFIGS
}

func Default() Config {
	return Config{
		Name:         "ipod-bt",
		Pin:          "0000",
		PairingMode:  "open",
		Discoverable: "idle",
		AutoConnect:  true,
		Codecs:       []string{"AAC", "aptX", "aptX-HD"},
		Force44k1:    true,
		Resampler:    "auto",
		Buffer:       500,
		Debug:        true,
	}
}

// Load never fails completely: whatever is wrong in the file is returned as a
// list of errors and keeps its default. A typo must not make the car silent.
func Load(path string) (Config, []error) {
	f, err := os.Open(path)
	if err != nil {
		return Default(), []error{err}
	}
	defer f.Close()
	return Parse(f)
}

func Parse(r io.Reader) (Config, []error) {
	c := Default()
	var errs []error
	sc := bufio.NewScanner(r)
	for n := 1; sc.Scan(); n++ {
		// Notepad likes to add a byte order mark
		line := strings.TrimSpace(strings.TrimPrefix(sc.Text(), "\ufeff"))
		if line == "" || line[0] == '#' {
			continue
		}
		key, value, ok := strings.Cut(line, "=")
		if !ok {
			errs = append(errs, fmt.Errorf("line %d: not KEY=VALUE", n))
			continue
		}
		key, value = strings.TrimSpace(key), strings.TrimSpace(value)
		if len(value) >= 2 && (value[0] == '"' || value[0] == '\'') && value[len(value)-1] == value[0] {
			value = value[1 : len(value)-1]
		}
		if err := c.set(key, value); err != nil {
			errs = append(errs, fmt.Errorf("line %d: %s: %v", n, key, err))
		}
	}
	if err := sc.Err(); err != nil {
		errs = append(errs, err)
	}
	return c, errs
}

func (c *Config) set(key, value string) (err error) {
	switch key {
	case "NAME":
		// limit of the Bluetooth device name
		if value == "" || len(value) > 248 {
			return fmt.Errorf("must have 1 to 248 bytes")
		}
		c.Name = value
	case "PIN":
		if len(value) < 1 || len(value) > 16 {
			return fmt.Errorf("must have 1 to 16 digits")
		}
		if strings.Trim(value, "0123456789") != "" {
			return fmt.Errorf("must consist of digits")
		}
		c.Pin = value
	case "PAIRING_MODE":
		if strings.EqualFold(value, "ssp") { // its name before 1.3
			value = "open"
		}
		c.PairingMode, err = oneOf(value, c.PairingMode, "open", "pin")
	case "DISCOVERABLE":
		c.Discoverable, err = oneOf(value, c.Discoverable, "idle", "always", "never")
	case "AUTO_CONNECT":
		c.AutoConnect, err = boolean(value, c.AutoConnect)
	case "AUTOPLAY":
		c.Autoplay, err = boolean(value, c.Autoplay)
	case "CODECS":
		var codecs []string
		for _, name := range strings.FieldsFunc(value, func(r rune) bool { return r == ',' || r == ' ' }) {
			name, err := oneOf(name, "", "SBC", "AAC", "aptX", "aptX-HD")
			if err != nil {
				return err
			}
			if name != "SBC" { // mandatory, always there
				codecs = append(codecs, name)
			}
		}
		c.Codecs = codecs
	case "FORCE_44K1":
		c.Force44k1, err = boolean(value, c.Force44k1)
	case "RESAMPLER":
		c.Resampler, err = oneOf(value, c.Resampler, "auto", "none", "zero-order-hold", "linear",
			"sinc-fastest", "sinc-medium", "sinc-best")
	case "BUFFER_MS":
		v, err := strconv.Atoi(value)
		if err != nil || v < 100 || v > 900 {
			return fmt.Errorf("must be a number from 100 to 900")
		}
		c.Buffer = v
	case "BUFFER_PERIOD_MS":
		return fmt.Errorf("is obsolete, see BUFFER_MS")
	case "PHONE_VOLUME":
		c.PhoneVolume, err = boolean(value, c.PhoneVolume)
	case "DEBUG":
		c.Debug, err = boolean(value, c.Debug)
	case "SWAP_CONFIGS":
		c.SwapConfigs, err = boolean(value, c.SwapConfigs)
	case "PRODUCT_ID":
		if strings.EqualFold(value, "auto") {
			c.ProductID = 0
			break
		}
		id, err := strconv.ParseUint(value, 0, 16)
		if err != nil {
			return fmt.Errorf("must be auto or a number like 0x1261")
		}
		c.ProductID = uint16(id)
	case "DEBUG_SHELL":
		// used by the start script
	default:
		return fmt.Errorf("unknown setting")
	}
	return err
}

func oneOf(value, old string, choices ...string) (string, error) {
	for _, choice := range choices {
		if strings.EqualFold(value, choice) {
			return choice, nil
		}
	}
	return old, fmt.Errorf("must be one of %s", strings.Join(choices, ", "))
}

func boolean(value string, old bool) (bool, error) {
	switch strings.ToLower(value) {
	case "1", "yes", "true", "on":
		return true, nil
	case "0", "no", "false", "off":
		return false, nil
	}
	return old, fmt.Errorf("must be 0 or 1")
}
