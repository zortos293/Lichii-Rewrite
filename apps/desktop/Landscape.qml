import QtQuick

Canvas {
    id: art
    required property int variation

    onVariationChanged: requestPaint()
    onPaint: {
        const ctx = getContext("2d")
        ctx.reset()
        const palettes = [
            ["#613d80", "#ffa18a", "#ffdf9d", "#bc5774", "#6d3561", "#322344", "#1d1734"],
            ["#364083", "#60c1d0", "#d4f9f0", "#5077ac", "#374580", "#232750", "#191731"],
            ["#392767", "#da8bea", "#ffecaf", "#9c63b4", "#643e88", "#362851", "#1b1536"],
            ["#18556a", "#a2e4c2", "#fff8c6", "#58a796", "#276972", "#124957", "#102938"],
            ["#bb495d", "#ffc66b", "#fff0c7", "#d87857", "#97394f", "#58233d", "#31192f"]
        ]
        const n = Math.max(variation, 0)
        const p = palettes[n % palettes.length]
        const sky = ctx.createLinearGradient(0, 0, 0, height * 0.72)
        sky.addColorStop(0, p[0])
        sky.addColorStop(0.75, p[1])
        sky.addColorStop(1, p[2])
        ctx.fillStyle = sky
        ctx.fillRect(0, 0, width, height)
        ctx.fillStyle = p[2]
        for (let i = 0; i < 48; ++i) {
            ctx.fillRect(((i * 37 + n) % 79) / 79 * width, ((i * i + n) % 67) / 160 * height, 1.5, 1.5)
        }
        const sun = width * (n % 2 ? 0.35 : 0.65)
        ctx.beginPath()
        ctx.arc(sun, height * 0.43, height * 0.21, 0, Math.PI * 2)
        ctx.fill()
        for (let layer = 0; layer < 3; ++layer) {
            ctx.fillStyle = p[3 + layer]
            ctx.beginPath()
            ctx.moveTo(0, height)
            for (let i = 0; i <= 22; ++i) {
                const x = i / 22
                const y = 0.56 + layer * 0.12 - Math.abs(0.5 - x) * 0.42 + Math.sin(i * 5 + layer + n) * 0.1
                ctx.lineTo(x * width, y * height)
            }
            ctx.lineTo(width, height)
            ctx.fill()
        }
        ctx.fillStyle = p[4]
        ctx.fillRect(0, 0.73 * height, width, height)
        for (let i = 0; i < 25; ++i) {
            ctx.fillStyle = i % 3 === 0 ? p[2] : p[1]
            ctx.fillRect(sun + Math.sin(i * 34) * height * 0.1 - height * 0.09, (0.74 + i * 0.011) * height,
                         height * (0.16 + Math.cos(i) * 0.12), 1.5)
        }
        ctx.fillStyle = p[6]
        for (let i = 0; i < 100; ++i) {
            const x = i / 99
            const y = 1.22 - Math.abs(x - 0.52) * (1 + Math.sin(i * 17 + n) * 0.3)
            ctx.beginPath()
            ctx.moveTo(x * width, y * height)
            ctx.lineTo((x - 0.04) * width, height)
            ctx.lineTo((x + 0.04) * width, height)
            ctx.fill()
        }
    }
}
