package main

import (
	"fmt"

	. "github.com/fogleman/fauxgl"
)

const (
	width  = 512
	height = 512
	fovy   = 30
	near   = 1
	far    = 50
)

var (
	eye    = V(2, 2, 2)
	center = V(0, 0, 0)
	up     = V(0, 0, 1)
)

// Renders a sphere with a strong specular highlight into the HDR target,
// then resolves it twice: once plainly and once with bloom.
func main() {
	mesh := NewSphere(4)
	mesh.SmoothNormals()

	matrix := LookAt(eye, center, up).Perspective(fovy, float64(width)/height, near, far)
	shader := NewPhongShader(matrix, V(1, 1, 1).Normalize(), eye)
	shader.ObjectColor = Color{0.8, 0.2, 0.1, 1}
	shader.AmbientColor = Color{0.1, 0.1, 0.1, 1}
	shader.DiffuseColor = Color{0.9, 0.9, 0.9, 1}
	shader.SpecularColor = Color{4, 4, 4, 1} // overbright highlight
	shader.SpecularPower = 64

	context := NewContext(width, height)
	context.ClearColor = Color{0.02, 0.02, 0.05, 1}
	context.Shader = shader
	context.EnableHDR()
	context.ClearColorBuffer()
	context.DrawMesh(mesh)

	settings := HDRSettings{
		Background:     Color{0.02, 0.02, 0.05, 1},
		Exposure:       1.0,
		BloomThreshold: 1.0,
		BloomStrength:  0,
		BloomLevels:    5,
	}

	plain, err := context.ResolveHDR(settings)
	if err != nil {
		panic(err)
	}
	if err := SavePNG("hdr_plain.png", plain); err != nil {
		panic(err)
	}

	settings.BloomStrength = 1.2
	bloom, err := context.ResolveHDR(settings)
	if err != nil {
		panic(err)
	}
	if err := SavePNG("hdr_bloom.png", bloom); err != nil {
		panic(err)
	}

	fmt.Println("wrote hdr_plain.png and hdr_bloom.png")
}
