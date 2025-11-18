#include "glib-object.h"
#include "glib.h"
#include "glibconfig.h"
#include "gst/gstbin.h"
#include "gst/gstcaps.h"
#include "gst/gstelement.h"
#include "gst/gstelementfactory.h"
#include "gst/gstevent.h"
#include "gst/gstghostpad.h"
#include "gst/gstinfo.h"
#include "gst/gstobject.h"
#include "gst/gstpad.h"
#include "gst/gstpadtemplate.h"
#include "gst/gstplugin.h"
#include "gst/gstpluginfeature.h"
#include "gst/gstversion.h"
#include <gst/gst.h>

#ifndef PACKAGE
#define PACKAGE "eospassthrough"
#endif

GST_DEBUG_CATEGORY_STATIC(eospassthrough_debug);
#define GST_CAT_DEFAULT eospassthrough_debug

typedef struct {
  GstBin parent;
  GstElement *Compositor;      // internal Compositor
  GstPad *SrcGhost;            // bin src, ghost of the comp.src
  GPtrArray *InternalSinks;    // Array of GstPad*, comp sink pads
  gint PrimaryIndex;           // primary sink index
  GstPad *PrimaryInternalSink; // cached pointer to comp.sink_%PrimaryIndex
  gint Draining;               // Atomic 0/1
} GstEosPassthroughBin;

typedef struct {
  GstBinClass parent_class;
} GstEosPassthroughBinClass;

G_DEFINE_TYPE(GstEosPassthroughBin, gst_eos_passthrough_bin, GST_TYPE_BIN)

static inline void update_primary_ptr(GstEosPassthroughBin *self) {
  GST_OBJECT_LOCK(self);
  self->PrimaryInternalSink = NULL;
  if (self->PrimaryIndex < 0 ||
      (guint)self->PrimaryIndex >= self->InternalSinks->len) {
    GST_OBJECT_UNLOCK(self);
    return;
  }
  self->PrimaryInternalSink =
      g_ptr_array_index(self->InternalSinks, self->PrimaryIndex);
  GST_OBJECT_UNLOCK(self);
}

static GstPadProbeReturn on_sink_event(GstPad *pad, GstPadProbeInfo *info,
                                       gpointer user_data) {
  g_assert(pad != NULL);
  g_assert(info != NULL);
  g_assert(user_data != NULL);

  GstEosPassthroughBin *self = (GstEosPassthroughBin *)user_data;
  if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM)) {
    return GST_PAD_PROBE_OK;
  }
  GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
  if (GST_EVENT_TYPE(event) != GST_EVENT_EOS) {
    return GST_PAD_PROBE_OK;
  }
  // There is an unlikely scenario where set_property and/or release_pad could
  // change PrimaryInternalSink concurrently
  GST_OBJECT_LOCK(self);
  if (pad != self->PrimaryInternalSink) {
    GST_OBJECT_UNLOCK(self);
    return GST_PAD_PROBE_OK;
  }
  GST_OBJECT_UNLOCK(self);

  if (!g_atomic_int_compare_and_exchange(&self->Draining, 0, 1)) {
    GST_DEBUG_OBJECT(self, "Already draining");
    return GST_PAD_PROBE_OK;
  }
  GST_INFO_OBJECT(self, "Primary pad EOS -> injecting EOS to other pads");
  GST_OBJECT_LOCK(self);
  for (guint i = 0; i < self->InternalSinks->len; ++i) {
    GstPad *q = g_ptr_array_index(self->InternalSinks, i);
    if (q != pad) {
      gst_pad_send_event(q, gst_event_new_eos());
    }
  }
  GST_OBJECT_UNLOCK(self);
  return GST_PAD_PROBE_OK;
}

static GstPad *request_new_pad(GstElement *element, GstPadTemplate *template,
                               const gchar *name, const GstCaps *caps) {
  g_assert(element != NULL);
  g_assert(template != NULL);

  GstEosPassthroughBin *self = (GstEosPassthroughBin *)element;

  GstPad *comp_sink =
      gst_element_request_pad_simple(self->Compositor, "sink_%u");
  if (!comp_sink) {
    GST_ERROR_OBJECT(self, "Failed to request sink pad from compositor");
    return NULL;
  }

  const gchar *comp_name = gst_pad_get_name(comp_sink);
  GstPad *ghost = gst_ghost_pad_new(comp_name, comp_sink);
  if (!ghost) {
    // failed to get the ghost so let him go
    gst_element_release_request_pad(self->Compositor, comp_sink);
    gst_object_unref(comp_sink);
    return NULL;
  }

  gst_pad_set_active(ghost, TRUE);
  if (!gst_element_add_pad(GST_ELEMENT(self), ghost)) {
    // Couldn't add the ghost pad to the element, so let him go
    gst_pad_set_active(ghost, FALSE);
    gst_object_unref(ghost);
    gst_element_release_request_pad(self->Compositor, comp_sink);
    gst_object_unref(comp_sink);
    return NULL;
  }

  g_ptr_array_add(self->InternalSinks, comp_sink);
  gst_pad_add_probe(comp_sink, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                    on_sink_event, self, NULL);
  update_primary_ptr(self);
  return ghost;
}

static void release_pad(GstElement *element, GstPad *pad) {
  g_assert(element != NULL);
  g_assert(pad != NULL);

  GstEosPassthroughBin *self = (GstEosPassthroughBin *)element;
  GstPad *target = gst_ghost_pad_get_target(GST_GHOST_PAD(pad));
  if (target) {
    GST_OBJECT_LOCK(self);
    for (guint i = 0; i < self->InternalSinks->len; ++i) {
      if (g_ptr_array_index(self->InternalSinks, i) == target) {
        g_ptr_array_remove_index(self->InternalSinks, i);
        break;
      }
    }
    GST_OBJECT_UNLOCK(self);
    gst_element_release_request_pad(self->Compositor, target);
    gst_object_unref(target);
  }
  gst_element_remove_pad(GST_ELEMENT(self), pad);
  update_primary_ptr(self);
}

enum { PROP_0, PROP_PRIMARY_INDEX };

static void set_property(GObject *object, guint prop_id, const GValue *value,
                         GParamSpec *pspec) {
  g_assert(object != NULL);
  g_assert(value != NULL);
  g_assert(pspec != NULL);

  GstEosPassthroughBin *self = (GstEosPassthroughBin *)object;
  switch (prop_id) {
  case PROP_PRIMARY_INDEX:
    self->PrimaryIndex = g_value_get_int(value);
    update_primary_ptr(self);
    break;
  default:
    G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
  }
}

static void get_property(GObject *object, guint prop_id, GValue *value,
                         GParamSpec *pspec) {
  g_assert(object != NULL);
  g_assert(value != NULL);
  g_assert(pspec != NULL);

  GstEosPassthroughBin *self = (GstEosPassthroughBin *)object;
  switch (prop_id) {
  case PROP_PRIMARY_INDEX:
    g_value_set_int(value, self->PrimaryIndex);
    break;
  default:
    G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
  }
}

static void gst_eos_passthrough_bin_init(GstEosPassthroughBin *self) {
  self->InternalSinks =
      g_ptr_array_new_with_free_func((GDestroyNotify)gst_object_unref);
  self->Compositor = gst_element_factory_make("compositor", "comp");
  g_return_if_fail(self->Compositor != NULL);
  gst_bin_add(GST_BIN(self), self->Compositor);

  GstPad *comp_src = gst_element_get_static_pad(self->Compositor, "src");
  g_return_if_fail(comp_src != NULL);
  self->SrcGhost = gst_ghost_pad_new("src", comp_src);
  gst_object_unref(comp_src);
  g_return_if_fail(self->SrcGhost != NULL);
  gst_pad_set_active(self->SrcGhost, TRUE);
  g_return_if_fail(gst_element_add_pad(GST_ELEMENT(self), self->SrcGhost));

  self->PrimaryIndex = 0;
  self->PrimaryInternalSink = NULL;
  self->Draining = 0;
}

static void dispose(GObject *object) {
  g_assert(object != NULL);

  GstEosPassthroughBin *self = (GstEosPassthroughBin *)object;
  if (self->InternalSinks) {
    g_ptr_array_free(self->InternalSinks, TRUE);
    self->InternalSinks = NULL;
  }
  G_OBJECT_CLASS(gst_eos_passthrough_bin_parent_class)->dispose(object);
}

static GstStateChangeReturn
gst_eos_passthrough_bin_change_state(GstElement *element,
                                     GstStateChange transition) {
  GstStateChangeReturn ret;
  GstEosPassthroughBin *self = (GstEosPassthroughBin *)element;

  switch (transition) {
  case GST_STATE_CHANGE_PAUSED_TO_READY:
  case GST_STATE_CHANGE_READY_TO_NULL:
    g_atomic_int_set(&self->Draining, 0);
    break;
  default:
    break;
  }

  ret = GST_ELEMENT_CLASS(gst_eos_passthrough_bin_parent_class)
            ->change_state(element, transition);
  return ret;
}

static void
gst_eos_passthrough_bin_class_init(GstEosPassthroughBinClass *klass) {
  GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

  gobject_class->dispose = dispose;
  gobject_class->set_property = set_property;
  gobject_class->get_property = get_property;

  g_object_class_install_property(
      gobject_class, PROP_PRIMARY_INDEX,
      g_param_spec_int("primary-pad-index", "Primary Pad Index",
                       "Zero-based index of the input pad that controls EOS", 0,
                       G_MAXINT, 0,
                       G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  gst_element_class_set_static_metadata(
      element_class, "EOS Passthrough Bin", "Bin/Video/Compositor",
      "Wraps Compositor; ends when primary pad sees EOS",
      "Jonathan Shipley <jonathan.shipley@flocksafety.com>");

  GstCaps *any = gst_caps_new_any();
  GstPadTemplate *src_t =
      gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS, any);
  gst_element_class_add_pad_template(element_class, src_t);
  gst_caps_unref(any);

  GstCaps *sinks_caps = gst_caps_from_string("video/x-raw");
  GstPadTemplate *sink_t = gst_pad_template_new("sink_%u", GST_PAD_SINK,
                                                GST_PAD_REQUEST, sinks_caps);
  gst_element_class_add_pad_template(element_class, sink_t);
  gst_caps_unref(sinks_caps);

  element_class->request_new_pad = request_new_pad;
  element_class->release_pad = release_pad;
  element_class->change_state = gst_eos_passthrough_bin_change_state;
}

static gboolean plugin_init(GstPlugin *plugin) {
  GST_DEBUG_CATEGORY_INIT(eospassthrough_debug, "eospassthrough", 0,
                          "EOS Passthrough bin");
  gboolean ok = gst_element_register(plugin, "eospassthrough", GST_RANK_NONE,
                                     gst_eos_passthrough_bin_get_type());
  if (!ok) {
    g_warning("gst_element_register(eospassthrough) failed.");
  }
  return ok;
}

GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, eospassthrough,
                  "Bin wrapper around compositor; ends when primary pad EOS",
                  plugin_init, "0.1.0", "LGPL", "eospassthrough",
                  "https://example.local")
