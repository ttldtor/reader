// Internal independent KF8 fixture generator. Run from this directory:
// go run . <output.azw3>. Source text and image pixels are original test data.
// The pinned MIT Go writer and BSD x/text are test-generation tools only.
package main

import (
	"fmt"
	"github.com/leotaku/mobi"
	"golang.org/x/text/language"
	"image"
	"image/color"
	"os"
	"strconv"
	"strings"
	"time"
)

func main() {
	if len(os.Args) != 2 {
		panic("provide output AZW3 path")
	}
	note := `<p id="note-two">é界 Note destination survives reconstruction.</p>`
	off := strings.ToUpper(strconv.FormatInt(int64(strings.Index(note, "Note destination")), 32))
	link := fmt.Sprintf("kindle:pos:fid:0001:off:%s", off)
	picture := image.NewRGBA(image.Rect(0, 0, 32, 16))
	for y := 0; y < 16; y++ {
		for x := 0; x < 32; x++ {
			picture.Set(x, y, color.RGBA{uint8(x * 7), uint8(y * 13), 170, 255})
		}
	}
	book := mobi.Book{
		Title: "Original independent KF8 corpus", Authors: []string{"Reader Fixture Author"},
		CreatedDate: time.Unix(946684800, 0).UTC(), PublishedDate: time.Unix(946684800, 0).UTC(),
		Language: language.English, UniqueID: 0x52445231,
		Images: []image.Image{picture},
		Chapters: []mobi.Chapter{
			{Title: "First authored chapter", Chunks: mobi.Chunks(
				`<h1 id="first">Alpha section marker.</h1><p>Unicode é界 before a <a href="`+link+`">note jump</a>.</p><p><tt>int sample = 42;</tt></p><img src="kindle:embed:0001?mime=image/jpeg"/>`,
				note)},
			{Title: "Second authored chapter", Chunks: mobi.Chunks(
				`<h1 id="second">Omega section marker.</h1><p>Second chapter must follow the first.</p>`,
				`<p id="last">Final independent fragment marker.</p>`)},
		},
	}
	file, err := os.Create(os.Args[1])
	if err != nil {
		panic(err)
	}
	if err = book.Realize().Write(file); err != nil {
		panic(err)
	}
	if err = file.Close(); err != nil {
		panic(err)
	}
	fmt.Println("Independent KF8 fixture written")
}
