import * as React from 'react';
import {createRoot} from "react-dom/client";
import {DockLayout, LayoutBase, ReopenResult, TabBase, TabData} from '../src';

interface DemoState {
  result: ReopenResult | '';
  pending: boolean;
  historyCount: number;
  delay: number;
  failNext: boolean;
}

let counter = 0;

function makeTab(id: string, title: string): TabData {
  return {
    id,
    title,
    closable: true,
    // content is rebuilt on every (re)load: closing always unmounts it and
    // reopening creates a fresh component instead of reusing the old editor
    content: (
      <div>
        <p>{title}</p>
        <p>Mount instance #{++counter}</p>
      </div>
    ),
  };
}

const defaultLayout: LayoutBase = {
  dockbox: {
    mode: 'horizontal',
    children: [
      {
        id: 'left-column',
        mode: 'vertical',
        children: [
          {id: 'panel-1', tabs: [makeTab('t1', 'Editor 1'), makeTab('t2', 'Editor 2')], activeId: 't1'},
          {id: 'panel-2', tabs: [makeTab('t3', 'Editor 3')]},
        ],
      },
      {id: 'panel-3', tabs: [makeTab('t4', 'Editor 4'), makeTab('t5', 'Editor 5')], activeId: 't4'},
    ],
  },
  floatbox: {
    mode: 'float',
    children: [
      {id: 'float-1', x: 80, y: 80, w: 280, h: 200, tabs: [makeTab('t6', 'Floating Editor')]},
    ],
  },
};

class Demo extends React.Component<{}, DemoState> {
  dockLayout: DockLayout;

  state: DemoState = {
    result: '',
    pending: false,
    historyCount: 0,
    delay: 800,
    failNext: false,
  };

  getRef = (r: DockLayout) => {
    this.dockLayout = r;
  };

  refreshHistory = () => {
    this.setState({historyCount: this.dockLayout?.getClosedTabs().length ?? 0});
  };

  // slow, optional-failing business loader; the DockLayout stays interactive
  // while this promise is pending
  loadClosedTab = (savedTab: TabBase): Promise<TabData | null> => {
    const {delay, failNext} = this.state;
    return new Promise((resolve, reject) => {
      window.setTimeout(() => {
        if (failNext) {
          this.setState({failNext: false});
          reject(new Error(`failed to load ${savedTab.id}`));
          return;
        }
        resolve(makeTab(savedTab.id, `Reopened ${savedTab.id}`));
      }, delay);
    });
  };

  onReopen = async () => {
    if (this.state.pending) {
      // repeated clicks reuse the same in-flight request and a single load
      return;
    }
    this.setState({pending: true, result: ''});
    let result: ReopenResult;
    try {
      result = await this.dockLayout.reopenClosedTab();
    } finally {
      this.setState({pending: false, historyCount: this.dockLayout.getClosedTabs().length});
    }
    this.setState({result});
  };

  render() {
    const {result, pending, historyCount, delay, failNext} = this.state;
    return (
      <div>
        <DockLayout ref={this.getRef} defaultLayout={defaultLayout} loadClosedTab={this.loadClosedTab}
                    onLayoutChange={this.refreshHistory}
                    style={{position: 'absolute', left: 10, top: 60, right: 10, bottom: 10}}/>
        <div className='top-panel'>
          <button className='btn' onClick={this.onReopen} disabled={pending || historyCount === 0}>
            {pending ? 'Reopening…' : 'Reopen Closed Tab'}
          </button>
          <span style={{marginLeft: 12}}>closed history: {historyCount}</span>
          <label style={{marginLeft: 16}}>
            load delay (ms)
            <input type='number' min={0} value={delay} style={{width: 80, marginLeft: 6}}
                   onChange={(e) => this.setState({delay: Number(e.target.value)})}/>
          </label>
          <label style={{marginLeft: 16}}>
            <input type='checkbox' checked={failNext}
                   onChange={(e) => this.setState({failNext: e.target.checked})}/>
            fail next load
          </label>
          <span style={{marginLeft: 16}}>
            last result: {result || '—'}
          </span>
        </div>
      </div>
    );
  }
}

createRoot(document.getElementById("app")).render(<React.StrictMode><Demo/></React.StrictMode>);
