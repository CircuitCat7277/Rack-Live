#import <Cocoa/Cocoa.h>
#import <CoreAudio/CoreAudio.h>
#import <WebKit/WebKit.h>
#define DONT_SET_USING_JUCE_NAMESPACE 1
#include "AudioEngine.h"
#include <iostream>

static NSString *ns(const juce::String& value) { return [NSString stringWithUTF8String:value.toRawUTF8()]; }
static juce::String str(NSString *value) { return value ? juce::String::fromUTF8(value.UTF8String) : juce::String(); }
// Use the current system output only for a Mac Audio bank without a saved
// output. Never silently substitute a device when a saved interface is offline.
static NSString *systemOutputName() {
    AudioDeviceID device=kAudioObjectUnknown;
    AudioObjectPropertyAddress address={kAudioHardwarePropertyDefaultOutputDevice,kAudioObjectPropertyScopeGlobal,kAudioObjectPropertyElementMain};
    UInt32 size=sizeof(device);
    if(AudioObjectGetPropertyData(kAudioObjectSystemObject,&address,0,nullptr,&size,&device)!=noErr || device==kAudioObjectUnknown)return @"";
    address.mSelector=kAudioObjectPropertyName;
    CFStringRef name=nullptr;
    size=sizeof(name);
    if(AudioObjectGetPropertyData(device,&address,0,nullptr,&size,&name)!=noErr || !name)return @"";
    return CFBridgingRelease(name);
}
static NSArray *names(const juce::StringArray& values) {
    NSMutableArray *a=[NSMutableArray array];
    for(const auto& s:values) [a addObject:ns(s)];
    return a;
}
// Coordinates are fractions of the complete, top-down plug-in panel, even
// when only part of its scaled editor is visible inside the rack.
@interface RLScrollSurface : NSView
@property(nonatomic,weak) WKWebView *web;
@property(nonatomic,strong) NSUserDefaults *prefs;
@property(nonatomic,copy) NSString *key;
@property(nonatomic,copy) NSString *pluginName;
@property(nonatomic) int slot;
@property(nonatomic) BOOL marking;
@property(nonatomic) NSPoint startPoint, endPoint;
@end
@implementation RLScrollSurface
- (BOOL)isFlipped { return YES; }
- (NSArray *)areas {
    NSArray *saved=[self.prefs arrayForKey:self.key];
    if(saved)return saved;
    if([self.pluginName localizedCaseInsensitiveContainsString:@"Genome"])
        return @[NSStringFromRect(NSMakeRect(.10,.51,.80,.39)),NSStringFromRect(NSMakeRect(.035,.25,.93,.066))];
    if([self.pluginName localizedCaseInsensitiveContainsString:@"TONE3000"]){
        CGFloat ratio=self.bounds.size.width/std::max<CGFloat>(1,self.bounds.size.height);
        NSMutableArray *zones=[NSMutableArray arrayWithObjects:NSStringFromRect(NSMakeRect(0,.14,.095,.68)),NSStringFromRect(NSMakeRect(.905,.14,.095,.68)),nil];
        if(ratio<3)[zones addObject:NSStringFromRect(NSMakeRect(.12,.075*ratio,.76,.058*ratio))];
        return zones;
    }
    return @[];
}
- (void)edit:(NSString *)mode {
    self.marking=[mode isEqual:@"add"];
    self.startPoint=self.endPoint=NSZeroPoint;
    if([mode isEqual:@"clear"])[self.prefs setObject:@[] forKey:self.key];
    if([mode isEqual:@"reset"])[self.prefs removeObjectForKey:self.key];
    self.needsDisplay=YES;
}
- (NSView *)hitTest:(NSPoint)point {
    NSPoint p=[self convertPoint:point fromView:self.superview];
    if(!NSPointInRect(p,self.bounds))return nil;
    if(self.marking)return self;
    NSEvent *e=NSApp.currentEvent;
    if(e.type==NSEventTypeRightMouseDown || (e.modifierFlags & NSEventModifierFlagCommand))return nil;
    if(e.modifierFlags & NSEventModifierFlagOption)return self;
    NSPoint unit=NSMakePoint(p.x/self.bounds.size.width,p.y/self.bounds.size.height);
    for(NSString *area in self.areas)if(NSPointInRect(unit,NSRectFromString(area)))return self;
    return nil;
}
- (NSRect)selection {
    NSPoint a=self.startPoint,b=self.endPoint;
    return NSIntersectionRect(self.bounds,NSMakeRect(std::min(a.x,b.x),std::min(a.y,b.y),fabs(a.x-b.x),fabs(a.y-b.y)));
}
- (void)drawRect:(NSRect)dirty {
    if(!self.marking)return;
    CGFloat w=self.bounds.size.width,h=self.bounds.size.height;
    [[NSColor.cyanColor colorWithAlphaComponent:.18] setFill];
    for(NSString *area in self.areas){
        NSRect r=NSRectFromString(area);
        NSRectFillUsingOperation(NSMakeRect(r.origin.x*w,r.origin.y*h,r.size.width*w,r.size.height*h),NSCompositingOperationSourceOver);
    }
    [[NSColor.cyanColor colorWithAlphaComponent:.4] setFill];
    NSRectFillUsingOperation(self.selection,NSCompositingOperationSourceOver);
    [NSColor.cyanColor setFill];NSFrameRect(self.bounds);
}
- (void)mouseDown:(NSEvent *)e {
    self.startPoint=self.endPoint=self.marking?[self convertPoint:e.locationInWindow fromView:nil]:e.locationInWindow;
}
- (void)mouseDragged:(NSEvent *)e {
    if(self.marking){
        self.endPoint=[self convertPoint:e.locationInWindow fromView:nil];
        self.needsDisplay=YES;
        return;
    }
    CGFloat delta=e.locationInWindow.y-self.endPoint.y;
    self.endPoint=e.locationInWindow;
    if(fabs(delta)>0)[self.web evaluateJavaScript:[NSString stringWithFormat:@"scrollRackFace(%d,0,%g)",self.slot,(double)delta] completionHandler:nil];
}
- (void)mouseUp:(NSEvent *)e {
    if(!self.marking)return;
    self.endPoint=[self convertPoint:e.locationInWindow fromView:nil];
    NSRect r=self.selection;
    if(r.size.width>=12 && r.size.height>=12){
        CGFloat w=self.bounds.size.width,h=self.bounds.size.height;
        NSRect unit=NSMakeRect(r.origin.x/w,r.origin.y/h,r.size.width/w,r.size.height/h);
        [self.prefs setObject:[self.areas arrayByAddingObject:NSStringFromRect(unit)] forKey:self.key];
    }
    self.marking=NO;
    self.needsDisplay=YES;
}
@end

// A slot owns its clipping view and JUCE peer. The graph node outlives
// the editor even if a routing edit removes it from the graph.
struct RackFace {
    juce::AudioProcessorGraph::Node::Ptr node;
    NSView *clip=nil,*canvas=nil;
    RLScrollSurface *surface=nil;
    juce::Component host;
    std::unique_ptr<juce::AudioProcessorEditor> editor;
    int width=0,height=0;

    explicit RackFace(juce::AudioProcessorGraph::Node::Ptr owner):node(owner){}
    bool attach(WKWebView *web,NSUserDefaults *prefs,int uid){
        auto* p=node->getProcessor();
        if(!p->hasEditor() || p->getActiveEditor())return false;
        editor.reset(p->createEditorAndMakeActive());
        if(!editor || editor->getWidth()<1 || editor->getHeight()<1)return false;
        clip=[[NSView alloc] initWithFrame:NSZeroRect];
        clip.wantsLayer=YES;clip.layer.masksToBounds=YES;clip.hidden=YES;
        canvas=[[NSView alloc] initWithFrame:NSMakeRect(0,0,editor->getWidth(),editor->getHeight())];
        [clip addSubview:canvas];[web addSubview:clip];
        host.setSize(editor->getWidth(),editor->getHeight());
        host.addAndMakeVisible(*editor);
        host.addToDesktop(0,(__bridge void*)canvas);
        host.setVisible(true);
        surface=[[RLScrollSurface alloc] initWithFrame:canvas.frame];
        surface.web=web;surface.slot=uid;surface.prefs=prefs;
        surface.pluginName=ns(p->getName());
        auto *instance=dynamic_cast<juce::AudioPluginInstance*>(p);
        surface.key=[@"rackScroll." stringByAppendingString:instance?ns(instance->getPluginDescription().createIdentifierString()):surface.pluginName];
        [clip addSubview:surface positioned:NSWindowAbove relativeTo:canvas];
        return true;
    }
    bool position(WKWebView *web,NSArray* rect){
        if(rect.count!=8)return false;
        CGFloat a[8];
        for(NSUInteger k=0;k<8;++k){a[k]=[rect[k] doubleValue];if(!std::isfinite(a[k]))return false;}
        const int w=std::max(1,editor->getWidth()),h=std::max(1,editor->getHeight());
        const CGFloat scale=std::min(a[6]/w,a[7]/h);
        if(scale<=0||a[2]<=0||a[3]<=0)return false;
        clip.frame=NSMakeRect(a[0],web.isFlipped?a[1]:web.bounds.size.height-a[1]-a[3],a[2],a[3]);
        if(width!=w||height!=h)host.setSize(w,h);
        canvas.frame=NSMakeRect(a[4]+(a[6]-w*scale)*0.5,a[3]-a[5]-(a[7]+h*scale)*0.5,w*scale,h*scale);
        if(!NSEqualRects(canvas.bounds,NSMakeRect(0,0,w,h)))canvas.bounds=NSMakeRect(0,0,w,h);
        surface.frame=canvas.frame;
        clip.hidden=NO;
        const bool changed=width!=w||height!=h;
        width=w;height=h;
        return changed;
    }
    ~RackFace(){
        host.setVisible(false);
        editor.reset();
        host.removeFromDesktop();
        [clip removeFromSuperview];
    }
};
struct Bank {
    // Lightweight view model only. DSP nodes, device callbacks and editors
    // remain owned by this bank across WebKit document lifetimes.
    NSMutableArray *strips=nil;
    int groups=0;
    void remember(NSDictionary *panel){
        if(!panel)return;
        strips=[panel[@"strips"] mutableCopy];
        groups=[panel[@"groups"] intValue];
    }
    void rememberStrip(int i, NSDictionary *message){
        if(i<0 || i>=(int)strips.count || !message[@"strip"])return;
        NSMutableDictionary *strip=[message[@"strip"] mutableCopy];
        strip[@"fx"]=strips[i][@"fx"];
        strips[i]=strip;
        groups=[message[@"groups"] intValue];
    }
    std::unique_ptr<RackEngine> engine;
    bool enabled=false, waiting=false, resumeOnEnable=false, deferredStart=false;
    bool stopping=false;
    bool monitoringRequested() const {
        return engine && !stopping && (engine->isRunning() || engine->isConnecting());
    }
    void disable(bool macAudio, bool active){
        resumeOnEnable=macAudio && (active || waiting || deferredStart);
        enabled=waiting=deferredStart=false;
    }
    NSString *input=@"", *output=@"";
    double rate=0;
    int buffer=0;
    juce::Array<juce::PluginDescription> plugins;
    NSDictionary *excluded=nil;
    int pendingSlot=0;
    NSString *pendingMode=nil;
    std::map<int,std::unique_ptr<RackFace>> faces;
};
@interface Console : NSObject<WKScriptMessageHandler,NSWindowDelegate,WKNavigationDelegate>
@property(nonatomic,strong) WKWebView *web;
@property(nonatomic,strong) NSWindow *window;
@property(nonatomic,strong) NSTimer *timer;
@property(nonatomic,strong) NSTimer *heartbeat;
@property(nonatomic) BOOL checking;
@end

@implementation Console {
    Bank _banks[2];
    int _selected;
    bool _meters, _busy, _minimal, _dimUnfocused, _requestedResume;
    NSString *_last[2];
    bool _attached, _reloadTest, _terminated, _badBlock;
    int _blocks, _detachedBlocks;
    NSTimer *_probe;
    id _rackWheelMonitor;
    NSUInteger _page;
    juce::AudioProcessor* _testMeter;
    RackEngine* _testBank;
    NSArray *_postCache,*_preCache;
    std::unique_ptr<juce::TemporaryFile> _testSession;
    NSUserDefaults *_windowPrefs;

}
// A vendor view sits above WebKit, so its wheel events never reach the rack DOM.
// Intercept only the visible, clipped editor rectangles in the console window.
- (BOOL)routeRackWheel:(NSEvent*)event at:(NSPoint)point {
    if(!_attached || _banks[_selected].faces.empty())return NO;
    for(const auto& entry:_banks[_selected].faces){
        auto *clip=entry.second->clip;
        if(clip.hidden || !NSPointInRect(point,clip.frame))continue;
        const auto scale=event.hasPreciseScrollingDeltas?1.0:36.0;
        double dx=-event.scrollingDeltaX*scale,dy=-event.scrollingDeltaY*scale;
        if((event.modifierFlags & NSEventModifierFlagShift) && dx==0){dx=dy;dy=0;}
        if(dx!=0.0 || dy!=0.0)
            [self.web callAsyncJavaScript:@"scrollRackFace(slot,dx,dy)"
                arguments:@{@"slot":@(entry.first),@"dx":@(dx),@"dy":@(dy)}
                inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
        return YES;
    }
    return NO;
}
- (void)audioDidWake:(NSNotification *)notification {
    auto& mac=_banks[1];
    if(mac.enabled && mac.monitoringRequested())mac.engine->systemDidWake();
}
- (void)start {
    if(!self.checking)[NSWorkspace.sharedWorkspace.notificationCenter addObserver:self
        selector:@selector(audioDidWake:) name:NSWorkspaceDidWakeNotification object:nil];
    _windowPrefs=self.checking?[[NSUserDefaults alloc] initWithSuiteName:@"au.racklive.console.editor-check"]:NSUserDefaults.standardUserDefaults;
    _banks[1].excluded=self.checking?@{}:([_windowPrefs dictionaryForKey:@"excludedApps"]?:@{});
    _meters=true;
    [NSUserDefaults.standardUserDefaults registerDefaults:@{@"minimizeUnfocused":@YES}];
    _dimUnfocused=[NSUserDefaults.standardUserDefaults boolForKey:@"minimizeUnfocused"];
    if(!self.checking && [[NSUserDefaults.standardUserDefaults dictionaryForKey:@"MacAudioSetup"][@"input"] isEqual:@"Selected App Audio"]) {
        _banks[1].input=@"Selected App Audio";
    }
    _minimal=[NSUserDefaults.standardUserDefaults boolForKey:@"minimizeMotion"];
    WKWebViewConfiguration *config=[WKWebViewConfiguration new];
    [config.userContentController addScriptMessageHandler:self name:@"rail"];
    [config.userContentController addUserScript:[[WKUserScript alloc] initWithSource:(self.checking?@"window.rackHost=true;window.rackMac=true;window.rackCheck=true":@"window.rackHost=true;window.rackMac=true") injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES]];
    NSString *prefs=[NSString stringWithFormat:@"window.minimalUnfocused=%d;window.useSelectedApps=%d",int(_dimUnfocused),int([_banks[1].input isEqual:@"Selected App Audio"])];
    [config.userContentController addUserScript:[[WKUserScript alloc] initWithSource:prefs injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES]];
    if(_minimal)[config.userContentController addUserScript:[[WKUserScript alloc] initWithSource:@"window.minimalMotion=true" injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES]];
    self.web=[[WKWebView alloc] initWithFrame:NSMakeRect(0,0,1280,824) configuration:config];
    self.web.navigationDelegate=self;
    self.window=[[NSWindow alloc] initWithContentRect:self.web.frame styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskMiniaturizable|NSWindowStyleMaskResizable backing:NSBackingStoreBuffered defer:NO];
    self.window.title=@"Rack Live";
    self.window.releasedWhenClosed=NO;
    self.window.delegate=self;
    self.window.minSize=NSMakeSize(820,680);
    self.window.contentView=self.web;
    __weak Console *weakConsole=self;
    _rackWheelMonitor=[NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskScrollWheel handler:^NSEvent*(NSEvent *event){
        Console *owner=weakConsole;
        if(owner && event.window==owner.window && !owner->_banks[owner->_selected].faces.empty()){
            const NSPoint point=[owner.web convertPoint:event.locationInWindow fromView:nil];
            if([owner routeRackWheel:event at:point])return nil;
        }
        return event;
    }];
    [self.window center];
    [NSApp activateIgnoringOtherApps:YES];
    [self.window makeKeyAndOrderFront:nil];
    NSURL *page=[NSBundle.mainBundle URLForResource:@"Rail" withExtension:@"html"];
    if(page && page.URLByDeletingLastPathComponent) [self.web loadFileURL:page allowingReadAccessToURL:page.URLByDeletingLastPathComponent];
}
- (void)windowWillClose:(NSNotification*)note { juce::JUCEApplication::quit(); }
- (void)shutdown {
    [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:self];
    if(_rackWheelMonitor){[NSEvent removeMonitor:_rackWheelMonitor];_rackWheelMonitor=nil;}
    [self.heartbeat invalidate];
    [self.timer invalidate];
    [self.web.configuration.userContentController removeScriptMessageHandlerForName:@"rail"];
    for(auto& b:_banks){b.faces.clear();b.engine.reset();}
}
- (void)detachPage {
    _attached=false;
    ++_page;
    _busy=false;
    _postCache=_preCache=nil;
    for(auto& b:_banks)b.faces.clear();
    [self refresh]; // device opens and the capture watchdog outlive the UI
}
- (void)webView:(WKWebView*)view didStartProvisionalNavigation:(WKNavigation*)navigation {
    [self detachPage];
}
- (void)webViewWebContentProcessDidTerminate:(WKWebView*)view {
    _terminated=true;
    [self detachPage];
    [view reload];
}
- (void)attachPage {
    if(_attached)return;
    _attached=true;
    _meters=true;
    _last[0]=_last[1]=nil;
    if(!_banks[0].strips && !_banks[1].strips){
        _requestedResume=false;
        [self.web callAsyncJavaScript:@"attachConsole(null,excluded)" arguments:@{@"excluded":_banks[1].excluded.allKeys}
            inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
        return;
    }
    NSMutableArray *banks=[NSMutableArray array];
    for(auto& bank:_banks){
        if(!bank.engine || !bank.strips){[banks addObject:@{}];continue;}
        auto& engine=*bank.engine;
        NSMutableDictionary *values=[NSMutableDictionary dictionary];
        NSMutableArray *editors=[NSMutableArray array];
        for(int ch=0;ch<engine.getRackCount();++ch){
            auto& r=engine.getRack(ch);
            for(size_t slot=0;slot<r.ids.size();++slot){
                if(!r.ids[slot]||!r.pluginNodes[slot])continue;
                auto* processor=r.pluginNodes[slot]->getProcessor();
                if(processor->getActiveEditor())[editors addObject:@(r.ids[slot])];
                NSMutableArray *params=[NSMutableArray array];
                for(auto* param:processor->getParameters()){
                    if(params.count==32)break;
                    [params addObject:@(100*param->getValue())];
                }
                values[@(r.ids[slot]).stringValue]=params;
            }
        }
        [banks addObject:@{@"strips":bank.strips,@"groups":@(bank.groups),@"values":values,@"editors":editors,
            @"enabled":@(bank.enabled),@"live":@(engine.isRunning()),@"waiting":@(bank.waiting),
            @"selectedApps":@([bank.input isEqual:@"Selected App Audio"]),@"configured":@(bank.input.length && bank.output.length)}];
    }
    NSDictionary *session=@{@"banks":banks,@"selected":@(_selected),@"minimal":@(_minimal),
                            @"dim":@(_dimUnfocused),@"focused":@(self.window.isKeyWindow)};
    [self.web callAsyncJavaScript:@"attachConsole(session,excluded)" arguments:@{@"session":session,@"excluded":_banks[1].excluded.allKeys}
        inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
    for(int j=0;j<2;j++)if(_banks[j].engine)[self catalog:j];
    [self refresh];
}
- (BOOL)graphicsVisible {
    return _attached && !self.window.miniaturized && (self.window.occlusionState&NSWindowOcclusionStateVisible);
}
- (void)webView:(WKWebView*)view decidePolicyForNavigationAction:(WKNavigationAction*)action decisionHandler:(void (^)(WKNavigationActionPolicy))answer {
    answer(action.request.URL.isFileURL && [action.request.URL.lastPathComponent isEqual:@"Rail.html"] ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (void)emit:(NSDictionary*)data {
    if(!_attached)return;
    [self.web callAsyncJavaScript:@"macEvent(data)" arguments:@{@"data":data} inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
}
- (void)startBank:(int)j automatic:(BOOL)automatic {
    auto& b=_banks[j];
    if(!b.enabled || !b.engine)return;
    if(self.checking){
        if(automatic && j==1 && b.engine->getRackCount()>0 && b.engine->getRack(0).appAudio.id=="test.audio.player")
            [self.web evaluateJavaScript:@"window.reenableVerified=true" completionHandler:nil];
        return;
    }
    auto& e=*b.engine;
    b.waiting=false;
    // A rapid disable/enable may race a cancelled device open. Wait for it
    // to finish before opening the same route again.
    b.stopping=false;
    b.deferredStart=e.isConnecting();
    if(b.deferredStart)return;
    [NSUserDefaults.standardUserDefaults setInteger:j forKey:@"lastBank"];
    if(!b.input.length || !b.output.length || !e.getAudioDeviceNames(false).contains(str(b.output)) ||
            (!j && !e.getAudioDeviceNames(true).contains(str(b.input)))){
        [self emit:@{@"op":@"deviceUnavailable",@"bank":@(j)}];return;
    }
    if(j && [b.input isEqual:@"Selected App Audio"]){
        bool any=false;
        for(int ch=0;ch<e.getRackCount();ch++)any|=e.getRack(ch).appAudio.id.isNotEmpty();
        if(!any){b.waiting=true;return;}
    }
    _last[j]=nil;
    if(!e.isRunning() && !e.selectDevice(str(b.input),str(b.output),b.rate,b.buffer) && j &&
       [b.input isEqual:@"Selected App Audio"] && e.getStatus().startsWith("None of the selected apps"))
        b.waiting=true;
}
- (void)statusTick {
    auto& mac=_banks[1];
    // One process inventory serves discovery and the existing capture watchdog.
    const bool watch=mac.enabled && mac.engine && !mac.engine->isConnecting()
        && (mac.waiting || (mac.engine->isRunning() && mac.engine->isAppGroupSelected()));
    const auto playing=watch?NativeAudioTap::playingAppProcesses():std::vector<AppAudioProcessState>{};
    if(watch && !self.checking && _attached && [mac.input isEqual:@"Selected App Audio"]){
        NSMutableArray *items=[NSMutableArray array];
        for(const auto& state:playing){
            const auto& app=state.source;
            if(app.id.isEmpty() || app.id=="com.vorssaint.utils" || mac.excluded[ns(app.id)])continue;
            bool assigned=false;
            for(int n=0;n<mac.engine->getRackCount();++n)
                assigned |= mac.engine->getRack(n).appAudio.id==app.id;
            if(!assigned && !NativeAudioTap::playsToLoopback(state))[items addObject:@{@"id":ns(app.id),@"name":ns(app.name)}];
        }
        if(items.count)[self emit:@{@"bank":@1,@"op":@"discover",@"items":items}];
    }
    if(!self.checking && mac.waiting && watch){
        for(const auto& state:playing){
            const auto& source=state.source;
            for(int i=0;i<mac.engine->getRackCount();++i){
                if(mac.engine->getRack(i).appAudio.id!=source.id)continue;
                mac.waiting=false;
                if(mac.engine->getAudioDeviceNames(false).contains(str(mac.output)))
                    mac.engine->selectDevice(str(mac.input),str(mac.output),mac.rate,mac.buffer);
                _last[1]=nil;[self refresh];return;
            }
        }
    }
    if(mac.enabled && mac.engine && mac.engine->isRunning()){
        mac.engine->checkAppCapture(playing);
        if(mac.engine->isConnecting())[self refresh];
    }
    auto& b=_banks[_selected];
    if(!b.enabled || !b.engine || !b.engine->isRunning() || ![self graphicsVisible])return;
    auto& e=*b.engine;
    [self emit:@{@"op":@"metrics",@"bank":@(_selected),@"cpu":@(100*e.getCpuUsage()),@"xruns":@(e.getXRunCount()),@"rate":@(e.getSampleRate()),@"frames":@(e.getBufferSize())}];
}
- (void)refresh {
    bool work=false, active=false;
    for(int j=0;j<2;j++){
        auto& b=_banks[j];
        if(!b.engine)continue;
        auto& e=*b.engine;
        if(!e.isConnecting())b.stopping=false;
        if(b.deferredStart && !e.isConnecting())[self startBank:j automatic:YES];
        const bool live=e.isRunning(), opening=e.isConnecting();
        work|=opening; active|=live||b.waiting;
        NSString *status=b.waiting?@"Waiting for app playback":ns(e.getStatus());
        NSString *key=[NSString stringWithFormat:@"%d%d%d%@",live,opening,b.enabled,status];
        if(![_last[j] isEqual:key]){
            _last[j]=key;
            [self emit:@{@"op":@"status",@"bank":@(j),@"live":@(live),@"opening":@(opening),@"waiting":@(b.waiting),@"enabled":@(b.enabled),@"configured":@(b.input.length && b.output.length),@"message":status,@"rate":@(live?e.getSampleRate():0),@"frames":@(live?e.getBufferSize():0),@"count":@(e.getActiveChannelNames(true).size())}];
        }
        if(!live || j!=_selected || !_meters || ![self graphicsVisible])continue;
        work=true;
        if(_busy)continue;
        NSMutableArray *post=[NSMutableArray array],*pre=[NSMutableArray array];
        for(int i=0;i<e.getRackCount();i++){
            auto* m=static_cast<GainMeterProcessor*>(e.getRack(i).meterNode->getProcessor());
            float pl=m->preLeft.load(),pr=m->preRight.load(),l=m->peakLeft.load(),r=m->peakRight.load();
            if(i==e.getRackCount()-1){
                [post addObjectsFromArray:@[@(l),@(r)]];
                [pre addObjectsFromArray:@[@(pl),@(pr)]];
            }else{[post addObject:@(std::max(l,r))];[pre addObject:@(std::max(pl,pr))];}
        }
        if([post isEqualToArray:_postCache] && [pre isEqualToArray:_preCache])continue;
        _postCache=post;_preCache=pre;
        const auto page=_page;
        _busy=true;
        __weak Console *weak=self;
        [self.web callAsyncJavaScript:@"if(index===macIndex)updateMeters(post,pre)" arguments:@{@"index":@(j),@"post":post,@"pre":pre} inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:^(id,NSError *){Console *owner=weak;if(owner && owner->_page==page)owner->_busy=false;}];
    }
    if(active && !self.heartbeat){
        __weak Console *weak=self;
        self.heartbeat=[NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer*){[weak statusTick];}];
        self.heartbeat.tolerance=0.1;
    }else if(!active){[self.heartbeat invalidate];self.heartbeat=nil;}
    if(work && !self.timer){
        __weak Console *weak=self;
        self.timer=[NSTimer scheduledTimerWithTimeInterval:((_dimUnfocused&&!self.window.isKeyWindow)?0.5:(_minimal?0.2:0.05)) repeats:YES block:^(NSTimer*){[weak refresh];}];
    }else if(!work){[self.timer invalidate];self.timer=nil;}
}
- (void)focusChanged:(BOOL)focused {
    [self.web evaluateJavaScript:focused?@"window.setConsoleFocus?.(true)":@"window.setConsoleFocus?.(false)" completionHandler:nil];
    if(_dimUnfocused){[self.timer invalidate]; self.timer=nil; [self refresh];}
}
- (void)windowDidBecomeKey:(NSNotification*)note { [self focusChanged:YES]; }
- (void)windowDidResignKey:(NSNotification*)note { [self focusChanged:NO]; }
- (void)visibilityChanged {
    if(![self graphicsVisible]){
        for(auto& bank:_banks)bank.faces.clear();
    }else [self.web evaluateJavaScript:@"window.syncRackFaces?.(true)" completionHandler:nil];
    _postCache=_preCache=nil;
    [self refresh];
}
- (void)windowDidMiniaturize:(NSNotification*)notification { [self visibilityChanged]; }
- (void)windowDidDeminiaturize:(NSNotification*)notification { [self visibilityChanged]; }
- (void)windowDidChangeOcclusionState:(NSNotification*)notification { [self visibilityChanged]; }
- (void)catalog:(int)j {
    auto& b=_banks[j];
    b.plugins=b.engine->getKnownPlugins().getTypes();
    if(self.checking)std::cout<<"Cached effects "<<b.plugins.size()<<std::endl;
    NSMutableArray *items=[NSMutableArray array], *companies=[NSMutableArray array], *keys=[NSMutableArray array];
    for(const auto& p:b.plugins){
        [keys addObject:ns(p.createIdentifierString())];
        [items addObject:ns(p.pluginFormatName+" · "+p.name)];
        [companies addObject:ns(p.manufacturerName.trim())];
    }
    [self emit:@{@"bank":@(j),@"op":@"choices",@"items":items,@"companies":companies,@"keys":keys}];
}
- (void)userContentController:(WKUserContentController*)controller didReceiveScriptMessage:(WKScriptMessage*)message {
    if(!message.frameInfo.isMainFrame || ![message.body isKindOfClass:NSDictionary.class])return;
    NSDictionary *d=message.body;
    int j=[d[@"bank"] intValue], i=[d[@"i"] intValue], k=[d[@"k"] intValue], uid=[d[@"id"] intValue];
    if(j<0 || j>1)return;
    auto& b=_banks[j];
    auto op=str(d[@"op"]);
    if(op=="attach"){[self attachPage];return;}
    if(!_attached)return;
    if(op=="panel"){b.remember(d[@"panel"]);return;}
    if(op=="testDrag" && self.checking){
        auto it=b.faces.find(uid);
        if(it==b.faces.end())return;
        RLScrollSurface *view=it->second->surface;
        NSPoint point=[view convertPoint:NSMakePoint(10,10) toView:nil];
        auto event=[&](NSEventType type,CGFloat y){
            return [NSEvent mouseEventWithType:type location:NSMakePoint(point.x,point.y+y) modifierFlags:0 timestamp:0 windowNumber:view.window.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1];
        };
        if(!view.marking)return;
        [view edit:@"clear"];[view edit:@"add"];
        [view mouseDown:event(NSEventTypeLeftMouseDown,0)];
        [view mouseUp:[NSEvent mouseEventWithType:NSEventTypeLeftMouseUp location:NSMakePoint(point.x+50,point.y-50) modifierFlags:0 timestamp:0 windowNumber:view.window.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]];
        auto target=[&](CGFloat x,CGFloat y){
            NSPoint pos=[view convertPoint:NSMakePoint(x,y) toView:self.web.superview];
            return [self.web hitTest:pos];
        };
        if(view.areas.count!=1 || target(30,30)!=view || target(90,30)==view){
            std::cout<<"FAIL rack hit regions"<<std::endl;return;
        }
        [view edit:@"reset"];
        if(target(90,30)==view && !view.areas.count)return;
        if(view.areas.count){
            NSRect area=NSRectFromString(view.areas.firstObject);
            if(target(NSMidX(area)*view.bounds.size.width,NSMidY(area)*view.bounds.size.height)!=view){
                std::cout<<"FAIL default region "<<view.pluginName.UTF8String<<std::endl;return;
            }
        }
        [view mouseDown:event(NSEventTypeLeftMouseDown,0)];
        [view mouseDragged:event(NSEventTypeLeftMouseDragged,48)];
        std::cout<<"PASS native drag and area storage "<<view.pluginName.UTF8String<<" "<<it->second->width<<" x "<<it->second->height<<std::endl;
        return;
    }
    if(op=="testWheel" && self.checking){
        const auto it=b.faces.find(uid);
        if(it==b.faces.end())return;
        const auto rect=it->second->clip.frame;
        auto wheel=CGEventCreateScrollWheelEvent(nullptr,kCGScrollEventUnitPixel,2,-48,0);
        if(!wheel)return;
        const BOOL routed=[self routeRackWheel:[NSEvent eventWithCGEvent:wheel] at:NSMakePoint(NSMidX(rect),NSMidY(rect))];
        CFRelease(wheel);
        if(routed)std::cout<<"PASS inline editor wheel interception "<<uid<<std::endl;
        return;
    }
    if(op=="testReload" && self.checking){
        _testBank=_banks[1].engine.get();
        _testMeter=_banks[0].engine->getRack(0).meterNode->getProcessor();
        _reloadTest=true;
        std::cout<<"PASS console, bank selection, disable and re-enable, settings"<<std::endl;
        if([NSProcessInfo.processInfo.arguments containsObject:@"--check-crash"]){
            _testBank->checkOfflineBlock(true);
            _probe=[NSTimer scheduledTimerWithTimeInterval:.002 repeats:YES block:^(NSTimer*){
                if(!self->_testBank->checkOfflineBlock(false))self->_badBlock=true;
                if(!self->_attached)++self->_detachedBlocks;
                if(++self->_blocks==20)std::cout<<"READY for renderer exit"<<std::endl;
            }];
        }else [self.web reload];
        return;
    }
    if(op=="graph" || op=="load" || op=="restore" || op=="enable")b.faces.clear();
    if(op=="focus")_banks[1-j].faces.clear();
    if(op=="check" && self.checking){
        if(_probe){
            [_probe invalidate];
            bool ok=_terminated && !_badBlock && _detachedBlocks && _testBank->checkOfflineBlock(false);
            std::cout<<(ok?"PASS":"FAIL")<<" stereo blocks "<<_blocks<<" detached "<<_detachedBlocks<<std::endl;
            if(!ok)juce::JUCEApplication::getInstance()->setApplicationReturnValue(1);
        }
        if(_reloadTest && (_testBank!=_banks[1].engine.get() ||
           _banks[0].engine->getRack(0).meterNode->getProcessor()!=_testMeter)){
            std::cerr<<"FAIL engine or meter replaced during reload"<<std::endl;
            juce::JUCEApplication::getInstance()->setApplicationReturnValue(1);
        }
        if(![d[@"result"] hasPrefix:@"PASS"])juce::JUCEApplication::getInstance()->setApplicationReturnValue(1);
        std::cout<<str(d[@"result"])<<std::endl;
        juce::JUCEApplication::quit();return;
    }
    if(op=="persist" || op=="resume"){
        if(self.checking && !_testSession)_testSession=std::make_unique<juce::TemporaryFile>(".json");
        const auto file=self.checking?_testSession->getFile():RackEngine::workspaceDirectory().getChildFile("last-mix.json");
        auto defaults=NSUserDefaults.standardUserDefaults;
        if(op=="persist"){
            file.getParentDirectory().createDirectory();
            const bool disabled=[d[@"json"] length]==0;
            // Disable suppresses automatic playback, but must not erase the routing
            // and plug-in state needed for the next manual start.
            if(disabled || file.replaceWithText(str(d[@"json"]))){
                if(!self.checking)[defaults setBool:disabled forKey:@"bankDisabledOnLaunch"];
            }else [self.web evaluateJavaScript:@"notifyRail('Unable to save startup mix')" completionHandler:nil];
            return;
        }
        if(_requestedResume)return;
        _requestedResume=true;
        const bool paused=!self.checking && [defaults boolForKey:@"bankDisabledOnLaunch"];
        NSInteger j0=[defaults objectForKey:@"lastBank"]?[defaults integerForKey:@"lastBank"]:([defaults dictionaryForKey:@"MacAudioSetup"]?1:0);
        NSDictionary *saved=[defaults dictionaryForKey:j0?@"MacAudioSetup":@"LiveRackSetup"];
        [self.web callAsyncJavaScript:@"resumeLastMix(saved,bank,configured,paused)" arguments:@{@"paused":@(paused),@"saved":ns(file.loadFileAsString()),@"bank":@(j0),@"configured":@(!self.checking && saved!=nil)} inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
        return;
    }
    if(op=="start" && self.checking){
        if(j==1 && [b.input isEqual:@"Mac Audio"] && b.engine && b.engine->getRackCount()>0 && b.engine->getRack(0).inputPair==0){
            std::cout<<"PASS unassigned Mac Audio starts on stereo input (devices closed)"<<std::endl;
            [self.web evaluateJavaScript:@"window.systemStartVerified=true" completionHandler:nil];
        }
        if([d[@"automatic"] boolValue] && j==1 && b.engine && b.engine->getRack(0).appAudio.id=="test.audio.player"){
            b.waiting=true; // simulate a saved app awaiting playback in the offline check
            std::cout<<"PASS saved app restored before automatic Start (devices closed)"<<std::endl;
            [self.web evaluateJavaScript:@"window.startupVerified=true" completionHandler:nil];
        }
        return;
    }
    if(op=="motion"){
        _minimal=[d[@"enabled"] boolValue];
        _dimUnfocused=[d[@"unfocused"] boolValue];
        if(!self.checking){
            [NSUserDefaults.standardUserDefaults setBool:_minimal forKey:@"minimizeMotion"];
            [NSUserDefaults.standardUserDefaults setBool:_dimUnfocused forKey:@"minimizeUnfocused"];
        }
        [self.timer invalidate]; self.timer=nil;
        [self refresh];return;
    }
    if(op=="focus"){_postCache=_preCache=nil;_selected=j;_meters=[d[@"meters"] boolValue];_last[j]=nil;[self refresh];return;}
    if(op=="enable"){
        if(![d[@"enabled"] boolValue]){
            if(b.enabled){
                b.disable(j==1,b.monitoringRequested());
                if(b.engine)b.engine->disconnect();
            }
            _last[j]=nil;[self refresh];return;
        }
        b.enabled=true;
        if(!b.engine){
            auto dir=RackEngine::workspaceDirectory().getChildFile(j?"MacAudio":"LiveRack");
            b.engine=std::make_unique<RackEngine>(false,dir,j==0);
            b.input=j?@"Mac Audio":ns(b.engine->selectedInput);
            b.output=ns(b.engine->selectedOutput);
            b.rate=b.engine->getPreferredSampleRate();b.buffer=b.engine->getPreferredBufferSize();
            NSDictionary *saved=[NSUserDefaults.standardUserDefaults dictionaryForKey:j?@"MacAudioSetup":@"LiveRackSetup"];
            if(saved && !self.checking){
                b.input=saved[@"input"]; b.output=saved[@"output"];
                b.rate=[saved[@"rate"] doubleValue]; b.buffer=[saved[@"buffer"] intValue];
            }
            if(j && !b.output.length)b.output=systemOutputName();
            [self catalog:j];
        }
        const bool resume=std::exchange(b.resumeOnEnable,false);
        if(resume)[self startBank:j automatic:YES];
        _last[j]=nil;[self refresh];
        if(!resume && [d[@"startIfIdle"] boolValue])
            [self emit:@{@"op":@"startRequested",@"bank":@(j)}];
        return;
    }
    if(op=="settings" && !b.enabled){
        [self emit:@{@"bank":@(j),@"op":@"display",@"scan":@(b.engine!=nullptr && !b.engine->isConnecting())}];return;
    }
    if(op=="scan" && b.engine && !b.engine->isRunning() && !b.engine->isConnecting()){
        auto& e=*b.engine;
        e.scanPlugins(true);
        [self catalog:j];
        if(_banks[1-j].engine){
            _banks[1-j].engine->scanPlugins(false);
            [self catalog:1-j];
        }
        return;}
    if(!b.enabled || !b.engine)return;
    auto& e=*b.engine;
    if(op=="editScroll"){
        auto it=b.faces.find(uid);
        if(it!=b.faces.end())[it->second->surface edit:d[@"mode"]];
        else { b.pendingSlot=uid;b.pendingMode=d[@"mode"]; } // Menu temporarily unmounts editors.
        return;
    }
    if(op=="rackFaces"){
        if(j!=_selected || ![self graphicsVisible])return;
        NSDictionary *frames=d[@"frames"];
        for(auto it=b.faces.begin();it!=b.faces.end();){
            if(!frames[@(it->first).stringValue])it=b.faces.erase(it);
            else ++it;
        }
        for(int ch=0;ch<e.getRackCount();++ch){
            auto& rack=e.getRack(ch);
            for(size_t slot=0;slot<rack.ids.size();++slot){
                const int idNum=rack.ids[slot];
                if(!idNum || !rack.pluginNodes[slot])continue;
                NSArray* frame=frames[@(idNum).stringValue];
                if(!frame)continue;
                if(!frame.count){
                    auto it=b.faces.find(idNum);
                    if(it!=b.faces.end())it->second->clip.hidden=YES;
                    continue;
                }
                auto& face=b.faces[idNum];
                if(!face){
                    if(rack.pluginNodes[slot]->getProcessor()->getActiveEditor()){b.faces.erase(idNum);continue;}
                    face=std::make_unique<RackFace>(rack.pluginNodes[slot]);
                    if(!face->attach(self.web,_windowPrefs,idNum)){
                        b.faces.erase(idNum);
                        [self emit:@{@"op":@"faceMissing",@"bank":@(j),@"id":@(idNum)}];
                        continue;
                    }
                }
                if(b.pendingSlot==idNum){
                    [face->surface edit:b.pendingMode];
                    b.pendingSlot=0;b.pendingMode=nil;
                }
                if(face->position(self.web,frame)){
                    if(self.checking){
                        if(!face->editor->isShowing() || !face->canvas.window || !face->canvas.subviews.count)return;
                        NSPoint center=NSMakePoint(NSMidX(face->clip.frame),NSMidY(face->clip.frame));
                        NSView* hit=[self.web hitTest:[self.web convertPoint:center toView:self.web.superview]];
                        if(!hit || ![hit isDescendantOf:face->clip]){std::cout<<"Rack hit test missed"<<std::endl;return;}
                        std::cout<<"PASS interactive rack editor "<<idNum<<" visible count "<<b.faces.size()<<std::endl;
                    }
                    [self emit:@{@"op":@"faceSize",@"bank":@(j),@"id":@(idNum),@"w":@(face->width),@"h":@(face->height)}];
                }
            }
        }
        return;
    }
    if(op=="meters"){_postCache=_preCache=nil;if(j==_selected)_meters=[d[@"enabled"] boolValue];[self refresh];return;}
    if(op=="excludeApp" && j==1){
        NSString *key=d[@"app"][@"id"];
        if(!key.length)return;
        NSMutableDictionary *excluded=[b.excluded mutableCopy];
        if([d[@"exclude"] boolValue])excluded[key]=d[@"app"][@"name"]?:key;
        else [excluded removeObjectForKey:key];
        b.excluded=excluded;
        if(!self.checking)[_windowPrefs setObject:excluded forKey:@"excludedApps"];
        return;
    }
    if(op=="apps" && j==1){
        NSMutableArray *apps=[NSMutableArray array];
        if (NativeAudioTap::installedLoopName().isNotEmpty())
            [apps addObject:@{@"id":@(NativeAudioTap::virtualUID),@"name":@(NativeAudioTap::virtualName)}];
        for(const auto& app:NativeAudioTap::playingApps())
            [apps addObject:@{@"id":ns(app.id),@"name":ns(app.name)}];
        [self emit:@{@"bank":@1,@"op":@"apps",@"items":apps,@"excluded":b.excluded,@"i":@(i),@"supported":@(NativeAudioTap::sources().contains("Mac Audio"))}];
        return;
    }
    if(op=="capture" || op=="checkpoint"){
        NSMutableDictionary *states=[NSMutableDictionary dictionary];
        for(int ch=0;ch<e.getRackCount();ch++){
            auto& r=e.getRack(ch);
            for(size_t slot=0;slot<r.ids.size();slot++){
                if(!r.ids[slot] || !r.pluginNodes[slot])continue;
                auto* p=r.pluginNodes[slot]->getProcessor();
                if(auto* instance=dynamic_cast<juce::AudioPluginInstance*>(p)){
                    juce::MemoryBlock blob;
                    instance->getStateInformation(blob);
                    NSMutableArray *parameters=[NSMutableArray array];
                    for(auto* param:p->getParameters()){
                        if(parameters.count==32)break;
                        [parameters addObject:@(100*param->getValue())];
                    }
                    states[@(r.ids[slot]).stringValue]=@{@"blob":ns(blob.toBase64Encoding()),@"values":parameters};
                }
            }
        }
        [self emit:@{@"op":(op=="capture"?@"captured":@"checkpoint"),@"bank":@(j),@"states":states,@"ticket":d[@"ticket"]?d[@"ticket"]:@0}];return;
    }
    if(op=="restore"){
        auto fail=[&](NSString* reason){
            [self emit:@{@"op":@"restoreFailed",@"bank":@(j),@"message":reason}];
        };
        if(e.isConnecting()){fail(@"Wait for the current device change.");return;}
        NSArray *layout=d[@"layout"];
        if(layout.count<2 || layout.count>RackEngine::maxStrips){fail(@"Invalid layout");return;}
        // Build an unconnected graph first. A missing plug-in leaves the active rack intact.
        auto staged=std::make_unique<RackEngine>(false,RackEngine::workspaceDirectory().getChildFile(j?"MacAudio":"LiveRack"),j==0);
        auto bytes=[NSJSONSerialization dataWithJSONObject:layout options:0 error:nil];
        const auto rows=juce::JSON::parse(juce::String::fromUTF8((const char*)bytes.bytes,(int)bytes.length));
        staged->sync(rows);
        NSMutableArray *panels=[NSMutableArray array];
        for(int ch=0;ch<staged->getRackCount();ch++){
            NSArray *chain=d[@"chains"][(NSUInteger)ch];
            if(chain.count>8){fail(@"Too many inserts");return;}
            size_t slot=0;
            for(NSDictionary *fx in chain){
                NSString *key=fx[@"key"];
                juce::String error;
                {
                    const auto id=str(key);
                    const auto found=std::find_if(b.plugins.begin(),b.plugins.end(),[&](const auto& plugin){return plugin.createIdentifierString()==id;});
                    if(found==b.plugins.end() || !staged->insertPlugin(ch,(int)slot,*found,error)){
                        fail([NSString stringWithFormat:@"Could not load %@. Check installed effects and scan again.",fx[@"name"]]);return;
                    }
                }
                auto& r=staged->getRack(ch);
                r.ids[slot]=[fx[@"id"] intValue];
                auto* p=r.pluginNodes[slot]->getProcessor();
                if(p->hasEditor())[panels addObject:fx[@"id"]];
                juce::MemoryBlock blob;
                if(fx[@"blob"] && !blob.fromBase64Encoding(str(fx[@"blob"]))){fail(@"Invalid plug-in state");return;}
                if(blob.getSize())p->setStateInformation(blob.getData(),(int)blob.getSize());
                else{
                    int n=0;
                    for(NSDictionary *q in fx[@"params"]){
                        if(n>=p->getParameters().size())break;
                        auto* param=p->getParameters()[n++];
                        float v=[q[@"v"] floatValue];
                        param->setValueNotifyingHost(v/100.f);
                    }
                }
                staged->setPluginBypassed(ch,(int)slot,[fx[@"off"] boolValue]);
                ++slot;
            }
        }
        for(int ch=0;ch<staged->getRackCount();++ch){
            const auto mix=rows[ch]["mix"];
            if(!mix.isObject()){fail(@"Missing snapshot mix levels");return;}
            staged->mix(ch,float(mix["g"]),float(mix["trim"]),float(mix["pan"]),mix["sends"]);
        }
        const bool selected=j && [d[@"selectedApps"] boolValue];
        b.remember(d[@"panel"]);
        const bool kept=e.recallOnLiveDevice(*staged,selected);
        b.waiting=b.deferredStart=false;
        if(!kept){
            e.disconnect();
            b.engine=std::move(staged);
        }
        if(j)b.input=selected?@"Selected App Audio":@"Mac Audio";
        _last[j]=nil;
        [self emit:@{@"op":@"restored",@"bank":@(j),@"kept":@(kept),@"panels":panels}];
        [self refresh];return;
    }
    if(op=="moveStrip"){
        const int to=[d[@"to"] intValue], count=e.getRackCount();
        if(i<0 || to<0 || i>=count-1 || to>=count-1 || i==to)return;
        const auto source=e.getRack(i).id, target=e.getRack(to).id;
        if(source!=str(d[@"source"]) || target!=str(d[@"target"]) || e.getRack(i).isAux!=e.getRack(to).isAux)return;
        e.moveChannel(source,target);
        b.remember(d[@"panel"]);
        _postCache=_preCache=nil;
        return;
    }
    if(op=="graph"){
        NSArray *layout=d[@"layout"];
        if(![layout isKindOfClass:NSArray.class])return;
        auto bytes=[NSJSONSerialization dataWithJSONObject:layout options:0 error:nil];
        auto rows=juce::JSON::parse(juce::String::fromUTF8((const char*)bytes.bytes,(int)bytes.length));
        b.remember(d[@"panel"]);
        const int removed=d[@"removed"]?[d[@"removed"] intValue]:-1;
        if(removed>=0 && removed<e.getRackCount()-1 && rows.size()==e.getRackCount()-1){
            bool matches=true;
            for(int n=0;n<rows.size();++n)
                matches &= rows[n]["id"].toString()==e.getRack(n+(n>=removed)).id;
            if(matches){
                const auto id=e.getRack(removed).id;
                const bool app=j && e.getRack(removed).appAudio.id.isNotEmpty();
                const bool recapture=app && (b.monitoringRequested() || b.waiting || b.deferredStart);
                if(recapture){b.waiting=b.deferredStart=false;e.disconnect();}
                const bool systemInput=j && [b.input isEqual:@"Mac Audio"] && e.getRack(removed).inputPair>=0;
                e.removeChannel(id);
                // A running whole-Mac tap mutes the system source. Release it
                // when there is no longer any strip that can pass it through.
                if(systemInput && b.monitoringRequested()){
                    bool routed=false;
                    for(int n=0;n<e.getRackCount();++n)routed |= e.getRack(n).inputPair>=0;
                    if(!routed){b.stopping=true;b.deferredStart=false;e.disconnect();}
                }
                if(recapture)[self startBank:j automatic:YES];
                [self refresh];return;
            }
        }
        if([d[@"insertsOnly"] boolValue]){
            if(!e.syncInserts(rows))
                [self emit:@{@"op":@"failed",@"bank":@(j),@"message":@"Insert list changed. Check the current rack."}];
            [self refresh];return;
        }
        // Keep the live device for channel edits. A changed process tap
        // needs a new capture device after the new mix values arrive.
        const bool selected=j && [d[@"selectedApps"] boolValue];
        bool routed=false;
        juce::StringArray before,after;
        for(int n=0;n<e.getRackCount();++n){
            auto id=e.getRack(n).appAudio.id;
            if(id.isNotEmpty())before.add(id);
        }
        for(int n=0;n<rows.size();++n){
            auto id=rows[n]["app"]["id"].toString();
            if(id.isNotEmpty())after.add(id);
            if(!bool(rows[n]["bus"]) && int(rows[n]["input"])!=1)routed=true;
        }
        const bool sameSource=!j || (selected==[b.input isEqual:@"Selected App Audio"] && before==after);
        const bool keepDevice=sameSource && (selected ? !after.isEmpty() : routed);
        if(!keepDevice)b.waiting=b.deferredStart=false;
        if(j)b.input=selected?@"Selected App Audio":@"Mac Audio";
        e.sync(rows,keepDevice);
        [self refresh];return;
    }
    if(op=="mix"){
        b.rememberStrip(i,d);
        juce::Array<juce::var> sends;
        for(NSArray *pair in d[@"sends"])if(pair.count==2)sends.add(juce::var(juce::Array<juce::var>{[pair[0] doubleValue],[pair[1] doubleValue]}));
        e.mix(i,[d[@"g"] floatValue],[d[@"trim"] floatValue],[d[@"pan"] floatValue],sends);return;
    }
    if(op=="settings" || op=="detect"){
        NSArray *ins=j?@[@"Mac Audio",@"Auto App Audio"]:names(e.getAudioDeviceNames(true));
        NSArray *outs=names(e.getAudioDeviceNames(false));
        NSMutableArray *rates=[NSMutableArray array],*buffers=[NSMutableArray array];
        for(auto rate:e.getAvailableSampleRates())[rates addObject:@(rate)];
        for(auto size:e.getAvailableBufferSizes())[buffers addObject:@(size)];
        if(self.checking)std::cout<<"Available routes "<<ins.count<<" inputs "<<outs.count<<" outputs"<<std::endl;
        [self emit:@{@"bank":@(j),@"op":@"devices",@"inputs":ins,@"outputs":outs,@"input":(j && [b.input isEqual:@"Selected App Audio"]?@"Auto App Audio":b.input),@"excluded":b.excluded?:@{},@"output":b.output,@"rate":@(b.rate),@"buffer":@(b.buffer),@"rates":rates,@"buffers":buffers,@"actualRate":@(e.getSampleRate()),@"actualBuffer":@(e.getBufferSize())}];return;
    }
    if(op=="configure"){
        b.waiting=false;
        if(e.isRunning() || e.isConnecting())return;
        // Keep the saved JUCE source identifier compatible with earlier mixes.
        b.input=(j && [d[@"input"] isEqual:@"Auto App Audio"])?@"Selected App Audio":d[@"input"];b.output=d[@"output"];
        b.rate=[d[@"rate"] doubleValue];b.buffer=[d[@"buffer"] intValue];
        if(!self.checking && b.input.length && b.output.length)
            [NSUserDefaults.standardUserDefaults setObject:@{@"input":b.input,@"output":b.output,@"rate":@(b.rate),@"buffer":@(b.buffer)} forKey:j?@"MacAudioSetup":@"LiveRackSetup"];
        return;
    }
    if(op=="start" && !self.checking){
        [self startBank:j automatic:[d[@"automatic"] boolValue]];
        [self refresh];return;
    }
    if(op=="stop"){b.stopping=true;b.waiting=b.deferredStart=b.resumeOnEnable=false;e.disconnect();[self refresh];return;}
    if(op=="load" && i>=0 && i<e.getRackCount()){
        int slot=[d[@"slot"] intValue];
        if(slot<0 || slot>=8)return;
        juce::String error;
        bool ok=k>=0 && k<b.plugins.size() && e.insertPlugin(i,slot,b.plugins[k],error);
        if(!ok){[self emit:@{@"bank":@(j),@"op":@"failed",@"id":@(uid),@"message":ns(error)}];[self refresh];return;}
        auto& rack=e.getRack(i);
        rack.ids[(size_t)slot]=uid;
        auto* p=rack.pluginNodes[(size_t)slot]->getProcessor();
        NSMutableArray *params=[NSMutableArray array];
        for(auto* param:p->getParameters()){
            if(params.count>=32)break;
            [params addObject:@{@"name":ns(param->getName(32)),@"min":@0,@"max":@100,@"u":@"%",@"v":@(100*param->getValue())}];
        }
        NSDictionary *effect=@{@"id":@(uid),@"key":ns(b.plugins[k].createIdentifierString()),@"name":ns(p->getName()),@"hosted":@(p->hasEditor()),@"params":params};
        if(i<(int)b.strips.count){
            NSMutableDictionary *strip=[b.strips[i] mutableCopy];
            NSMutableArray *fx=[strip[@"fx"] mutableCopy];
            if(slot<=(int)fx.count)fx[slot]=effect;
            strip[@"fx"]=fx;b.strips[i]=strip;
        }
        [self emit:@{@"bank":@(j),@"op":@"loaded",@"i":@(i),@"effect":effect}];
        [self refresh];return;
    }
    if(!uid)return;
    for(int ch=0;ch<e.getRackCount();ch++)for(int s=0;s<8;s++){
        auto& r=e.getRack(ch);
        if(r.ids[(size_t)s]!=uid)continue;
        if(!r.pluginNodes[(size_t)s])return;
        if(op=="editor"){
            b.faces.erase(uid);
            auto* processor=r.pluginNodes[(size_t)s]->getProcessor();
            __weak Console *weak=self;
            auto* plugin=dynamic_cast<juce::AudioPluginInstance*>(processor);
            const auto identity=plugin?plugin->getPluginDescription().createIdentifierString():"external-"+processor->getName();
            NSString *key=ns("editorBounds-"+juce::String::toHexString(identity.hashCode64()));
            auto prefs=_windowPrefs;
            auto geometry=str([prefs stringForKey:key]);
            if(self.checking && geometry.isEmpty())geometry="60000 60000 470 320";
            auto* window=e.togglePluginEditor(ch,s,geometry,[weak,processor,j,uid,prefs,key](juce::String saved){
                [prefs setObject:ns(saved) forKey:key];
                Console *owner=weak;
                if(!owner)return;
                NSMutableArray *values=[NSMutableArray array];
                for(auto* param:processor->getParameters()){
                    if(values.count>=32)break;
                    [values addObject:@(100*param->getValue())];
                }
                [owner emit:@{@"op":@"editorClosed",@"bank":@(j),@"id":@(uid),@"values":values}];
            });
            if(!window){[self emit:@{@"op":@"editorMissing",@"bank":@(j),@"id":@(uid)}];return;}
            if(window->isVisible()){
                if(self.checking){
                    auto before=window->getBounds();
                    if(!juce::Desktop::getInstance().getDisplays().getRectangleList(true).intersectsRectangle(before))return;
                    std::cout<<"Editor layout "<<uid<<" saved "<<geometry<<" restored "<<before.toString()<<std::endl;
                    const auto area=juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.getLargestIntegerWithin();
                    auto target=area.withSizeKeepingCentre(uid==3?560:408,uid==3?338:282);
                    if(target.getWidth()==before.getWidth() || target.getPosition()==before.getPosition())
                        target=target.translated(15,10).withWidth(before.getWidth()==560?572:560);
                    window->setBounds(target);
                    if(!window->getPeer() || !window->isResizable() || window->getPosition()==before.getPosition()
                       || window->getWidth()==before.getWidth() || !window->getContentComponent()->isShowing())return;
                    std::cout<<"PASS standalone editor "<<uid<<" move and resize"<<std::endl;
                }
                [self emit:@{@"op":@"editorOpened",@"bank":@(j),@"id":@(uid)}];
            }
            return;
        }
        if(op=="bypass")e.setPluginBypassed(ch,s,[d[@"v"] boolValue]);
        if(op=="param"){
            auto& params=r.pluginNodes[(size_t)s]->getProcessor()->getParameters();
            if(k>=0 && k<params.size()){
                float v=[d[@"v"] floatValue];
                v/=100.f;
                params[k]->setValueNotifyingHost(juce::jlimit(0.f,1.f,v));
            }
        }
        return;
    }
}
@end

class RackApp final: public juce::JUCEApplication {
    Console *console;
public:
    const juce::String getApplicationName() override {return "Rack Live";}
    const juce::String getApplicationVersion() override {return JUCE_APPLICATION_VERSION_STRING;}
    bool moreThanOneInstanceAllowed() override {return getCommandLineParameters().contains("--check");}
    void initialise(const juce::String& args) override {
        if(args.contains("--check")){
            Bank check;
            check.disable(true,true);
            if(!check.resumeOnEnable){setApplicationReturnValue(1);quit();return;}
            check.disable(true,false);
            if(check.resumeOnEnable){setApplicationReturnValue(1);quit();return;}
            check.waiting=true;
            check.disable(true,false);
            if(!check.resumeOnEnable || check.waiting){setApplicationReturnValue(1);quit();return;}
            check.disable(false,true);
            if(check.resumeOnEnable){setApplicationReturnValue(1);quit();return;}
            std::cout<<"PASS Mac Audio resume policy"<<std::endl;
            auto err=RackEngine::runRoutingTests();
            if(err.isNotEmpty()){std::cerr<<err<<std::endl;setApplicationReturnValue(1);quit();return;}
            std::cout<<"PASS routing"<<std::endl;
        }
        console=[Console new];console.checking=args.contains("--check");[console start];
    }
    void shutdown() override {[console shutdown];console=nil;}
    void systemRequestedQuit() override {quit();}
    void anotherInstanceStarted(const juce::String&) override {}
};
START_JUCE_APPLICATION(RackApp)
