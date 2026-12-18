#include <linux/module.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/device.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/mutex.h>
#include <linux/completion.h>
#include <linux/workqueue.h>
#include <linux/list.h>
#include <linux/rculist.h>
#include <linux/srcu.h>
#include <linux/string.h>
#include <linux/err.h>
#include <linux/of_device.h>
#include <soc/qcom/qti_pmic_glink.h>
#include <mca/common/mca_log.h>
#include <mca/common/mca_adsp_glink.h>

#include "mca_adsp_glink_lifecycle.h"

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_adsp_glink"
#endif

#define MCA_ADSP_GLINK_OWNER 0x800A
#define MCA_ADSP_GLINK_QBG_OWNER 0x8009
#define MCA_ADSP_GLINK_MSG_REQ 1 /* hdr.type: request/response */
#define MCA_ADSP_GLINK_MSG_NOTIFY 2 /* hdr.type: async notification */
#define MCA_ADSP_GLINK_OPCODE_READ 1
#define MCA_ADSP_GLINK_OPCODE_WRITE 2
#define MCA_ADSP_PROP_DATA_LEN 256
#define MCA_ADSP_GLINK_TIMEOUT_MS 250

struct mca_adsp_glink_req_msg {
	struct pmic_glink_hdr hdr;
	u32 property_id;
	u32 seq;
	u8 data[MCA_ADSP_PROP_DATA_LEN];
} __packed;

struct mca_adsp_glink_resp_msg {
	struct pmic_glink_hdr hdr;
	u32 property_id;
	u32 retcode;
	u32 seq;
	u8 data[MCA_ADSP_PROP_DATA_LEN];
} __packed;

struct mca_adsp_glink_notify_msg {
	struct pmic_glink_hdr hdr;
	u32 property_id;
	u8 data[MCA_ADSP_PROP_DATA_LEN];
} __packed;

struct mca_adsp_glink_dev {
	struct device *dev;
	struct pmic_glink_client *client;
	struct mutex rw_lock;
	struct completion ack;
	int glink_state;
	struct work_struct sync_work;
	u32 cur_property_id;
	int retcode;
	u32 seq;
	u8 read_buf[MCA_ADSP_PROP_DATA_LEN];
};

struct mca_adsp_ops_node {
	struct list_head node;
	void *priv;
	struct mca_adsp_glink_ops *ops;
};

static struct mca_adsp_glink_dev __rcu *g_mca_adsp_glink;
static DEFINE_MUTEX(glink_dev_lock);
DEFINE_STATIC_SRCU(glink_dev_srcu);
static LIST_HEAD(g_mca_adsp_glink_ops_head);
static LIST_HEAD(g_mca_adsp_glink_qbg_ops_head);
static DEFINE_MUTEX(glink_ops_lock);
DEFINE_STATIC_SRCU(glink_ops_srcu);

int mca_adsp_glink_write_prop(int prop_id, void *value, size_t size)
{
	guard(srcu)(&glink_dev_srcu);
	struct mca_adsp_glink_dev *mca =
		srcu_dereference(g_mca_adsp_glink, &glink_dev_srcu);
	struct mca_adsp_glink_req_msg msg = { 0 };
	int ret = -1;

	if (!value || size >= MCA_ADSP_PROP_DATA_LEN || !mca)
		return -1;

	mutex_lock(&mca->rw_lock);
	mca->seq++;
	msg.hdr.owner = MCA_ADSP_GLINK_OWNER;
	msg.hdr.type = MCA_ADSP_GLINK_MSG_REQ;
	msg.hdr.opcode = MCA_ADSP_GLINK_OPCODE_WRITE;
	msg.property_id = prop_id;
	msg.seq = mca->seq;
	memcpy(msg.data, value, size);

	if (READ_ONCE(mca->glink_state) == 0) {
		mca_log_err("glink state is down\n");
		ret = -ENOTCONN;
		goto out;
	}

	reinit_completion(&mca->ack);
	mca->retcode = 0;
	mca->cur_property_id = prop_id;
	ret = pmic_glink_write(mca->client, &msg, sizeof(msg));
	if (ret == 0) {
		if (wait_for_completion_timeout(
			    &mca->ack,
			    msecs_to_jiffies(MCA_ADSP_GLINK_TIMEOUT_MS)) == 0) {
			mca_log_err("timed out sending message, prop_id: %d\n",
				    mca->cur_property_id);
			ret = -ETIMEDOUT;
		} else {
			ret = mca->retcode;
		}
		mca->cur_property_id = 0xffffffff;
	}
out:
	mutex_unlock(&mca->rw_lock);
	return ret;
}
EXPORT_SYMBOL(mca_adsp_glink_write_prop);

int mca_adsp_glink_read_prop(int prop_id, void *value, size_t size)
{
	guard(srcu)(&glink_dev_srcu);
	struct mca_adsp_glink_dev *mca =
		srcu_dereference(g_mca_adsp_glink, &glink_dev_srcu);
	struct mca_adsp_glink_req_msg msg = { 0 };
	int ret = -1;

	if (!value || size >= MCA_ADSP_PROP_DATA_LEN || !mca)
		return -1;

	mutex_lock(&mca->rw_lock);
	mca->seq++;
	msg.hdr.owner = MCA_ADSP_GLINK_OWNER;
	msg.hdr.type = MCA_ADSP_GLINK_MSG_REQ;
	msg.hdr.opcode = MCA_ADSP_GLINK_OPCODE_READ;
	msg.property_id = prop_id;
	msg.seq = mca->seq;

	if (READ_ONCE(mca->glink_state) == 0) {
		mca_log_err("glink state is down\n");
		ret = -ENOTCONN;
		goto out;
	}

	reinit_completion(&mca->ack);
	mca->retcode = 0;
	mca->cur_property_id = prop_id;
	ret = pmic_glink_write(mca->client, &msg, sizeof(msg));
	if (ret == 0) {
		if (wait_for_completion_timeout(
			    &mca->ack,
			    msecs_to_jiffies(MCA_ADSP_GLINK_TIMEOUT_MS)) == 0) {
			mca_log_err("timed out sending message, prop_id: %d\n",
				    mca->cur_property_id);
			ret = -ETIMEDOUT;
		} else {
			ret = mca->retcode;
			if (ret == 0) {
				memcpy(value, mca->read_buf, size);
				memset(mca->read_buf, 0,
				       MCA_ADSP_PROP_DATA_LEN);
			}
		}
		mca->cur_property_id = 0xffffffff;
	}
out:
	mutex_unlock(&mca->rw_lock);
	return ret;
}
EXPORT_SYMBOL(mca_adsp_glink_read_prop);

static int mca_adsp_register_ops(struct list_head *head,
				 struct mca_adsp_glink_ops *ops, void *priv)
{
	struct mca_adsp_ops_node *node, *old;

	if (!ops)
		return -EINVAL;
	node = kzalloc(sizeof(*node), GFP_KERNEL);
	if (!node)
		return -ENOMEM;
	node->ops = ops;
	node->priv = priv;

	mutex_lock(&glink_ops_lock);
	list_for_each_entry(old, head, node) {
		if (old->ops == ops && old->priv == priv) {
			mutex_unlock(&glink_ops_lock);
			kfree(node);
			return 0;
		}
	}
	list_add_rcu(&node->node, head);
	mutex_unlock(&glink_ops_lock);
	return 0;
}

static int mca_adsp_unregister_ops(struct list_head *head,
				   struct mca_adsp_glink_ops *ops, void *priv)
{
	struct mca_adsp_ops_node *node, *found = NULL;

	mutex_lock(&glink_ops_lock);
	list_for_each_entry(node, head, node) {
		if (node->ops == ops && node->priv == priv) {
			list_del_rcu(&node->node);
			found = node;
			break;
		}
	}
	mutex_unlock(&glink_ops_lock);
	if (!found)
		return -ENOENT;

	synchronize_srcu(&glink_ops_srcu);
	kfree(found);
	return 0;
}

int mca_adsp_glink_resister_ops(struct mca_adsp_glink_ops *ops, void *priv)
{
	return mca_adsp_register_ops(&g_mca_adsp_glink_ops_head, ops, priv);
}
EXPORT_SYMBOL(mca_adsp_glink_resister_ops);

int mca_adsp_glink_unregister_ops(struct mca_adsp_glink_ops *ops, void *priv)
{
	return mca_adsp_unregister_ops(&g_mca_adsp_glink_ops_head, ops, priv);
}
EXPORT_SYMBOL(mca_adsp_glink_unregister_ops);

int mca_adsp_glink_qbg_write_prop(int prop_id, void *value, size_t size)
{
	guard(srcu)(&glink_dev_srcu);
	struct mca_adsp_glink_dev *mca =
		srcu_dereference(g_mca_adsp_glink, &glink_dev_srcu);
	struct mca_adsp_glink_req_msg msg = { 0 };
	int ret = -1;

	if (!value || size >= MCA_ADSP_PROP_DATA_LEN || !mca)
		return -1;

	mutex_lock(&mca->rw_lock);
	mca->seq++;
	msg.hdr.owner = MCA_ADSP_GLINK_QBG_OWNER;
	msg.hdr.type = MCA_ADSP_GLINK_MSG_REQ;
	msg.hdr.opcode = MCA_ADSP_GLINK_OPCODE_WRITE;
	msg.property_id = prop_id;
	msg.seq = mca->seq;
	memcpy(msg.data, value, size);

	if (READ_ONCE(mca->glink_state) == 0) {
		mca_log_err("glink state is down\n");
		ret = -ENOTCONN;
		goto out;
	}

	reinit_completion(&mca->ack);
	mca->retcode = 0;
	mca->cur_property_id = prop_id;
	ret = pmic_glink_write(mca->client, &msg, sizeof(msg));
	if (ret == 0) {
		if (wait_for_completion_timeout(
			    &mca->ack,
			    msecs_to_jiffies(MCA_ADSP_GLINK_TIMEOUT_MS)) == 0) {
			mca_log_err("timed out sending message, prop_id: %d\n",
				    mca->cur_property_id);
			ret = -ETIMEDOUT;
		} else {
			ret = mca->retcode;
		}
		mca->cur_property_id = 0xffffffff;
	}
out:
	mutex_unlock(&mca->rw_lock);
	return ret;
}
EXPORT_SYMBOL(mca_adsp_glink_qbg_write_prop);

int mca_adsp_glink_qbg_read_prop(int prop_id, void *value, size_t size)
{
	guard(srcu)(&glink_dev_srcu);
	struct mca_adsp_glink_dev *mca =
		srcu_dereference(g_mca_adsp_glink, &glink_dev_srcu);
	struct mca_adsp_glink_req_msg msg = { 0 };
	int ret = -1;

	if (!value || size >= MCA_ADSP_PROP_DATA_LEN || !mca)
		return -1;

	mutex_lock(&mca->rw_lock);
	mca->seq++;
	msg.hdr.owner = MCA_ADSP_GLINK_QBG_OWNER;
	msg.hdr.type = MCA_ADSP_GLINK_MSG_REQ;
	msg.hdr.opcode = MCA_ADSP_GLINK_OPCODE_READ;
	msg.property_id = prop_id;
	msg.seq = mca->seq;

	if (READ_ONCE(mca->glink_state) == 0) {
		mca_log_err("glink state is down\n");
		ret = -ENOTCONN;
		goto out;
	}

	reinit_completion(&mca->ack);
	mca->retcode = 0;
	mca->cur_property_id = prop_id;
	ret = pmic_glink_write(mca->client, &msg, sizeof(msg));
	if (ret == 0) {
		if (wait_for_completion_timeout(
			    &mca->ack,
			    msecs_to_jiffies(MCA_ADSP_GLINK_TIMEOUT_MS)) == 0) {
			mca_log_err("timed out sending message, prop_id: %d\n",
				    mca->cur_property_id);
			ret = -ETIMEDOUT;
		} else {
			ret = mca->retcode;
			if (ret == 0) {
				memcpy(value, mca->read_buf, size);
				memset(mca->read_buf, 0,
				       MCA_ADSP_PROP_DATA_LEN);
			}
		}
		mca->cur_property_id = 0xffffffff;
	}
out:
	mutex_unlock(&mca->rw_lock);
	return ret;
}
EXPORT_SYMBOL(mca_adsp_glink_qbg_read_prop);

int mca_adsp_glink_qbg_resister_ops(struct mca_adsp_glink_ops *ops, void *priv)
{
	return mca_adsp_register_ops(&g_mca_adsp_glink_qbg_ops_head, ops, priv);
}
EXPORT_SYMBOL(mca_adsp_glink_qbg_resister_ops);

int mca_adsp_glink_qbg_unregister_ops(struct mca_adsp_glink_ops *ops, void *priv)
{
	return mca_adsp_unregister_ops(&g_mca_adsp_glink_qbg_ops_head, ops, priv);
}
EXPORT_SYMBOL(mca_adsp_glink_qbg_unregister_ops);

static int
mca_adsp_glink_handle_notification(struct mca_adsp_glink_dev *mca,
				   struct mca_adsp_glink_notify_msg *msg)
{
	struct mca_adsp_ops_node *n;
	struct list_head *head;
	int idx;

	head = (msg->hdr.owner == MCA_ADSP_GLINK_QBG_OWNER) ?
		       &g_mca_adsp_glink_qbg_ops_head :
		       &g_mca_adsp_glink_ops_head;

	mca_log_info("mca_adsp receive notification %d, owner %d\n",
		     msg->property_id, msg->hdr.owner);
	idx = srcu_read_lock(&glink_ops_srcu);
	list_for_each_entry_rcu(n, head, node,
				srcu_read_lock_held(&glink_ops_srcu)) {
		if (n->ops && n->ops->notification)
			n->ops->notification(msg->property_id, msg->data,
					     MCA_ADSP_PROP_DATA_LEN, n->priv);
	}
	srcu_read_unlock(&glink_ops_srcu, idx);
	return 0;
}

static int mca_adsp_glink_handle_message(struct mca_adsp_glink_dev *mca,
					 struct mca_adsp_glink_resp_msg *msg,
					 size_t len)
{
	if (len != sizeof(*msg))
		return -EINVAL;

	if (msg->seq != mca->seq ||
	    msg->property_id != mca->cur_property_id) {
		mca_log_err("unexpected response: seq %u, property %u\n",
			    msg->seq, msg->property_id);
		return 0;
	}

	if (msg->retcode == 0) {
		if (msg->hdr.opcode == MCA_ADSP_GLINK_OPCODE_READ)
			memcpy(mca->read_buf, msg->data,
			       MCA_ADSP_PROP_DATA_LEN);
	} else {
		mca_log_err(
			"glink retcode error, property_id: %d, retcode: %d, len: %lu %lu\n",
			msg->property_id, msg->retcode, len, sizeof(*msg));
		mca->retcode = msg->retcode;
	}
	complete(&mca->ack);
	return 0;
}

static int mca_adsp_glink_callback(void *priv, void *data, size_t len)
{
	struct mca_adsp_glink_dev *mca = priv;
	struct pmic_glink_hdr *hdr = data;

	if (!mca || !data || len < sizeof(*hdr))
		return -EINVAL;

	if (hdr->type == MCA_ADSP_GLINK_MSG_NOTIFY) {
		if (len != sizeof(struct mca_adsp_glink_notify_msg))
			return -EINVAL;
		return mca_adsp_glink_handle_notification(mca, data);
	}

	return mca_adsp_glink_handle_message(mca, data, len);
}

static void mca_adsp_glink_notify_state(bool up)
{
	struct mca_adsp_ops_node *n;
	struct list_head *heads[] = {
		&g_mca_adsp_glink_ops_head, &g_mca_adsp_glink_qbg_ops_head,
	};
	unsigned int i;
	int idx;

	idx = srcu_read_lock(&glink_ops_srcu);
	for (i = 0; i < ARRAY_SIZE(heads); i++) {
		list_for_each_entry_rcu(n, heads[i], node,
					srcu_read_lock_held(&glink_ops_srcu)) {
			if (!n->ops)
				continue;
			if (up && n->ops->glink_state_up)
				n->ops->glink_state_up(n->priv);
			else if (!up && n->ops->glink_state_down)
				n->ops->glink_state_down(n->priv);
		}
	}
	srcu_read_unlock(&glink_ops_srcu, idx);
}

static void mca_adsp_glink_sync_work(struct work_struct *work)
{
	mca_adsp_glink_notify_state(true);
}

static void mca_adsp_glink_state_cb(void *priv, enum pmic_glink_state state)
{
	struct mca_adsp_glink_dev *mca = priv;

	WRITE_ONCE(mca->glink_state, state);
	if (state == PMIC_GLINK_STATE_UP)
		queue_work(system_wq, &mca->sync_work);
	else
		mca_adsp_glink_notify_state(false);
}

static int mca_adsp_glink_probe(struct platform_device *pdev)
{
	struct mca_adsp_glink_dev *mca;
	struct pmic_glink_client_data client_data = { 0 };
	int ret;

	guard(mutex)(&glink_dev_lock);
	if (rcu_access_pointer(g_mca_adsp_glink))
		return -EBUSY;

	mca = devm_kzalloc(&pdev->dev, sizeof(*mca), GFP_KERNEL);
	if (!mca)
		return -ENOMEM;

	mca->dev = &pdev->dev;
	mca->cur_property_id = 0xffffffff;
	mutex_init(&mca->rw_lock);
	init_completion(&mca->ack);
	mca->glink_state = 1;
	INIT_WORK(&mca->sync_work, mca_adsp_glink_sync_work);

	client_data.name = "mca_adap_glink";
	client_data.id = MCA_ADSP_GLINK_OWNER;
	client_data.priv = mca;
	client_data.msg_cb = mca_adsp_glink_callback;
	client_data.state_cb = mca_adsp_glink_state_cb;

	mca->client = pmic_glink_register_client(&pdev->dev, &client_data);
	if (IS_ERR(mca->client)) {
		ret = PTR_ERR(mca->client);
		if (ret == -EPROBE_DEFER)
			return ret;
		mca_log_err("Error in registering with pmic_glink %d\n", ret);
		return ret;
	}

	platform_set_drvdata(pdev, mca);
	rcu_assign_pointer(g_mca_adsp_glink, mca);
	mca_log_err("probe ok\n");
	return 0;
}

static void mca_adsp_glink_remove(struct platform_device *pdev)
{
	struct mca_adsp_glink_dev *mca = platform_get_drvdata(pdev);
	int ret;

	guard(mutex)(&glink_dev_lock);
	if (!mca)
		return;

	/* Keep RX available until earlier synchronous requests have finished. */
	rcu_assign_pointer(g_mca_adsp_glink, NULL);
	synchronize_srcu(&glink_dev_srcu);
	ret = pmic_glink_unregister_client(mca->client);
	if (ret)
		mca_log_err("cannot unregister glink client: %d\n", ret);
	cancel_work_sync(&mca->sync_work);
	platform_set_drvdata(pdev, NULL);
}

static const struct of_device_id mca_adsp_match_table[] = {
	{ .compatible = "mca,adsp_glink" },
	{},
};

static struct platform_driver mca_adsp_driver = {
	.driver = {
		.name = "mca_adsp_glink",
		.of_match_table = mca_adsp_match_table,
	},
	.probe = mca_adsp_glink_probe,
	.remove = mca_adsp_glink_remove,
};
module_platform_driver(mca_adsp_driver);

MODULE_DESCRIPTION("mca glink driver");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
