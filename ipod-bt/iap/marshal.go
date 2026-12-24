package ipod

import (
	"bytes"
	"encoding"
	"encoding/binary"
	"fmt"
	"io"
	"reflect"
)

// Marshal encodes v in big endian order. Unlike binary.Write it also accepts
// structs that contain (nested) variable length slices, e.g. strings.
func Marshal(w io.Writer, v interface{}) error {
	if m, ok := v.(encoding.BinaryMarshaler); ok {
		b, err := m.MarshalBinary()
		if err != nil {
			return err
		}
		_, err = w.Write(b)
		return err
	}
	if b, ok := v.([]byte); ok {
		_, err := w.Write(b)
		return err
	}
	if binary.Size(v) >= 0 {
		return binary.Write(w, binary.BigEndian, v)
	}

	rv := reflect.Indirect(reflect.ValueOf(v))
	switch rv.Kind() {
	case reflect.Struct:
		for i := 0; i < rv.NumField(); i++ {
			if rv.Type().Field(i).PkgPath != "" {
				continue // unexported, padding
			}
			if err := Marshal(w, rv.Field(i).Interface()); err != nil {
				return err
			}
		}
		return nil
	case reflect.Slice:
		for i := 0; i < rv.Len(); i++ {
			if err := Marshal(w, rv.Index(i).Interface()); err != nil {
				return err
			}
		}
		return nil
	}
	return fmt.Errorf("cannot marshal %T", v)
}

// Unmarshal is the reverse of Marshal. A []byte field takes the remaining
// data, so it is only useful as the last field of a struct.
// Payloads come from the other end of the cable, a short one is an error and
// not a reason to crash.
func Unmarshal(r *bytes.Reader, v interface{}) (err error) {
	defer func() {
		if p := recover(); p != nil {
			err = fmt.Errorf("malformed %T: %v", v, p)
		}
	}()
	if m, ok := v.(encoding.BinaryUnmarshaler); ok {
		b, err := io.ReadAll(r)
		if err != nil {
			return err
		}
		return m.UnmarshalBinary(b)
	}
	if p, ok := v.(*[]byte); ok {
		*p, err = io.ReadAll(r)
		return err
	}
	if binary.Size(v) >= 0 {
		return binary.Read(r, binary.BigEndian, v)
	}

	rv := reflect.ValueOf(v)
	if rv.Kind() != reflect.Ptr || rv.IsNil() {
		return fmt.Errorf("cannot unmarshal into %T", v)
	}
	rv = rv.Elem()
	switch rv.Kind() {
	case reflect.Struct:
		for i := 0; i < rv.NumField(); i++ {
			if rv.Type().Field(i).PkgPath != "" {
				continue
			}
			if err := Unmarshal(r, rv.Field(i).Addr().Interface()); err != nil {
				return err
			}
		}
		return nil
	case reflect.Slice:
		size := binary.Size(reflect.New(rv.Type().Elem()).Interface())
		if size <= 0 {
			break
		}
		out := reflect.MakeSlice(rv.Type(), r.Len()/size, r.Len()/size)
		for i := 0; i < out.Len(); i++ {
			if err := binary.Read(r, binary.BigEndian, out.Index(i).Addr().Interface()); err != nil {
				return err
			}
		}
		rv.Set(out)
		return nil
	}
	return fmt.Errorf("cannot unmarshal into %T", v)
}
