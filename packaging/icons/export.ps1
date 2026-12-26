#Requires -Version 7.2
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Drawing.Common
if(!('WinBloodTiles' -as [type])){
Add-Type -ReferencedAssemblies @('System.Drawing.Common','System.Drawing.Primitives','System.Windows.Extensions','System.Private.Windows.Core','System.Private.Windows.GdiPlus') -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Drawing.Drawing2D;
using System.IO;
public static class WinBloodTiles {
    static int Byte(double n) => Math.Clamp((int)Math.Round(n),0,255);
    // Transfer the central ruby midtone to the Blood brand swatch. Retain
    // the light and dark folds and leave neutral tile pixels alone.
    static Color Ruby(Color c) {
        int saturation = c.R - Math.Max(c.G,c.B);
        if(saturation<10) return c;
        double weight=Math.Min(1,(saturation-10)/80.0);
        if(Math.Abs(c.R-230)<=3 && Math.Abs(c.G-39)<=3 && Math.Abs(c.B-72)<=4)
            return Color.FromArgb(0xdc,0x1f,0x3a);
        return Color.FromArgb(Byte(c.R-10*weight),Byte(c.G-8*weight),Byte(c.B-14*weight));
    }
    // Matte is pure white. Infer coverage from the rim just inside each edge.
    static Bitmap Tile(Bitmap src,int i) {
        var result=new Bitmap(700,700);
        int left=100+i%3*798,top=83+i/3*799;
        for(int y=0;y<700;y++) for(int x=0;x<700;x++) {
            var c=src.GetPixel(left+x,top+y);
            if(c.R>248 && c.B>248 && c.G>248) continue;
            if(i==0) c=Ruby(c);
            if(c.R>155 && c.G>155 && c.B>155) {
                var rim=src.GetPixel(left+x+(x<350?3:-3),top+y+(y<350?3:-3));
                int alpha=Byte(255.0*(255-c.G)/Math.Max(1,255-rim.G));
                c=Color.FromArgb(alpha,rim);
            }
            result.SetPixel(x,y,c);
        }
        return result;
    }
    static Bitmap Frame(Bitmap source,int size) {
        var b=new Bitmap(size,size);
        using var g=Graphics.FromImage(b);
        g.InterpolationMode=InterpolationMode.HighQualityBicubic;
        using var wrap=new ImageAttributes();
        wrap.SetWrapMode(WrapMode.TileFlipXY);
        g.DrawImage(source,new Rectangle(0,0,size,size),0,0,source.Width,source.Height,GraphicsUnit.Pixel,wrap);
        return b;
    }
    public static void Pack(string dir) {
        using var sheet=new Bitmap(Path.Combine(dir,"gemini-original.png"));
        if(sheet.Width!=2496 || sheet.Height!=1664) throw new InvalidDataException();
        string[] names={"winblood","search","task-manager","files","disk","bar"};
        int[] sizes={16,20,24,32,40,48,64,128,256};
        using var review=new Bitmap(720,336);
        using var g=Graphics.FromImage(review);
        g.Clear(Color.FromArgb(25,25,25));
        g.FillRectangle(Brushes.WhiteSmoke,0,168,720,168);
        for(int i=0;i<names.Length;i++) {
            using var tile=Tile(sheet,i);
            string file=Path.Combine(dir,names[i]);
            tile.Save(file+".png",ImageFormat.Png);
            using var data=new MemoryStream();
            using var output=new BinaryWriter(File.Create(file+".ico"));
            output.Write((ushort)0); output.Write((ushort)1); output.Write((ushort)sizes.Length);
            foreach(int n in sizes) {
                using var frame=Frame(tile,n);
                using var png=new MemoryStream();
                frame.Save(png,ImageFormat.Png);
                output.Write((byte)(n%256)); output.Write((byte)(n%256)); output.Write((ushort)0);
                output.Write((ushort)1); output.Write((ushort)32);
                output.Write((int)png.Length); output.Write(6+16*sizes.Length+(int)data.Length);
                png.WriteTo(data);
                if(n==16 || n==24 || n==32)
                    for(int y=0;y<=168;y+=168) g.DrawImageUnscaled(frame,i*120+(n==16?12:n==24?40:76),y+138-n/2);
            }
            output.Write(data.ToArray());
            using var large=Frame(tile,96);
            for(int y=0;y<=168;y+=168) g.DrawImageUnscaled(large,i*120+12,y+14);
        }
        review.Save(Path.Combine(dir,"preview.png"),ImageFormat.Png);
    }
}
'@
}
[WinBloodTiles]::Pack($PSScriptRoot)
