#!/usr/bin/env python3
"""Static native-grid heatmap of a CRC-validated E2 capture; no live acquisition."""
import argparse
from pathlib import Path
import numpy as np
from depth_data import load_capture, valid_mask, summarize, compare_uart_capture


def pixel_text(a,x,y):
    x,y=int(x),int(y)
    if not (0<=x<54 and 0<=y<42): return 'outside frame'
    valid=bool(valid_mask(a)[y,x])
    return f'x={x} y={y} depth={float(a[y,x]):.6g} mm '+('valid' if valid else 'invalid (original value)')


def create_figure(a,meta):
    import matplotlib.pyplot as plt
    from matplotlib.patches import Rectangle
    mask=valid_mask(a); stats=summarize(a,meta['frame_id'])
    cmap=plt.get_cmap('viridis').copy(); cmap.set_bad('#c8c8c8')
    fig,ax=plt.subplots(figsize=(10,8))
    image=ax.imshow(np.ma.array(a,mask=~mask,copy=True),origin='upper',
                    interpolation='nearest',cmap=cmap)
    fig.colorbar(image,ax=ax,label='Depth (mm)')
    ax.set(xlabel='Pixel x (0–53)',ylabel='Pixel y (0–41)',
           title=(f"VL53L9CX — measured 54×42 ZF32 — frame {meta['frame_id']}\n"
                  f"session {meta['session_id']:08x}, t={meta['timestamp_us']} µs (1 ms resolution)\n"
                  f"center (27,21): {stats['center_text']} mm; 3×3 ROI: {stats['roi_mean_text']} mm "
                  f"({stats['roi_valid']}/9 valid)"))
    ax.add_patch(Rectangle((25.5,19.5),3,3,fill=False,edgecolor='white',linewidth=1))
    ax.plot(27,21,'+',color='white',markersize=8)
    ax.format_coord=lambda x,y: pixel_text(a,int(np.floor(x+0.5)),int(np.floor(y+0.5)))
    annotation=ax.annotate('',xy=(0,0),xytext=(8,8),textcoords='offset points',
                           bbox={'facecolor':'white','alpha':0.9})
    annotation.set_visible(False)
    def click(event):
        if event.inaxes is ax and event.xdata is not None and event.ydata is not None:
            x,y=int(np.floor(event.xdata+0.5)),int(np.floor(event.ydata+0.5))
            annotation.xy=(x,y); annotation.set_text(pixel_text(a,x,y)); annotation.set_visible(True)
            fig.canvas.draw_idle()
    fig.canvas.mpl_connect('button_press_event',click)
    fig.text(0.5,0.015,'Gray = invalid; original values retained. One cell per sensor pixel; nearest display, no smoothing.',
             ha='center',fontsize=9)
    fig.tight_layout(rect=(0,0.04,1,1))
    return fig,ax,image


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture',type=Path,help='directory containing depth.npy and metadata.json')
    parser.add_argument('--save',type=Path,help='save a static PNG/PDF')
    parser.add_argument('--no-show',action='store_true',help='headless export; no window')
    parser.add_argument('--uart-log',type=Path,help='compare the SAME frame DEPTH line from recorded UART')
    args=parser.parse_args()
    if args.no_show:
        import matplotlib
        matplotlib.use('Agg')
    a,meta=load_capture(args.capture)
    if args.uart_log:
        compare_uart_capture(meta,args.uart_log.read_text())
        print(f"UART MATCH frame={meta['frame_id']} center/ROI/valid counts/CRC/timestamp/session agree")
    else:
        print('UART comparison pending: use --uart-log with this capture\'s recorded serial output')
    print(meta['summary'])
    fig,_,_=create_figure(a,meta)
    if args.save: fig.savefig(args.save,dpi=160)
    if not args.no_show:
        import matplotlib.pyplot as plt
        plt.show()


if __name__=='__main__': main()
